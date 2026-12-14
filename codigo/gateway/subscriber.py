#!/usr/bin/env python3
"""
subscriber.py (v2) — Receptor MQTT de la Tostadora.

- Sesión persistente (clean_session=False) y ACK manual: el ACK al broker se envía
  DESPUÉS de guardar en SQLite, así que no se pierden datos si el receptor se cae.
- Valida cada trama contra el esquema (arquitectura/ESQUEMA_TRAMA.md). Las inválidas se
  registran y se descartan sin detener el servicio.
- SQLite: UNIQUE(device_id, seq) + INSERT OR IGNORE (idempotente ante duplicados QoS 1),
  ts_origen y ts_recepcion, índices, modo WAL e inserciones en transacción.
- Estado de nodos (online/offline por Last Will) y last_seen.
- El publicador independiente lee desde esta base.
- Configuración por variables de entorno (archivo .env cargado por systemd).
"""
import json
from mqtt_v2 import validar_telemetria, validar_evento, guardar_telemetria, guardar_evento
import logging
import logging.handlers
import os
import signal
import sqlite3
import sys
import time

import paho.mqtt.client as mqtt

BASE = os.path.dirname(os.path.abspath(__file__))
DB_PATH = os.environ.get("TOSTADORA_DB", os.path.join(BASE, "tostadora.db"))
SCHEMA_PATH = os.path.join(BASE, "schema.sql")
LOG_DIR = os.path.join(BASE, "logs")

MQTT_HOST = os.environ.get("MQTT_HOST", "127.0.0.1")
MQTT_PORT = int(os.environ.get("MQTT_PORT", "1883"))
MQTT_USER = os.environ.get("MQTT_USER", "receptor")
MQTT_PASS = os.environ.get("MQTT_PASS")
CLIENT_ID = "rpi-receptor"
TOPICS = [("tostadora/+/telemetria", 1), ("tostadora/+/evento", 1), ("tostadora/+/estado", 1)]

log = logging.getLogger("receptor")
_apagando = False


# ── Logging (consola/journal + archivo rotativo) ───────────────────────────
def init_logging():
    os.makedirs(LOG_DIR, exist_ok=True)
    fmt = logging.Formatter("%(asctime)s %(levelname)s %(message)s")
    raiz = logging.getLogger()
    raiz.setLevel(logging.INFO)
    sh = logging.StreamHandler(sys.stdout)
    sh.setFormatter(fmt)
    fh = logging.handlers.RotatingFileHandler(
        os.path.join(LOG_DIR, "subscriber.log"), maxBytes=1_000_000, backupCount=3)
    fh.setFormatter(fmt)
    raiz.addHandler(sh)
    raiz.addHandler(fh)


# ── Validación de la trama ─────────────────────────────────────────────────


def abrir_db():
    con = sqlite3.connect(DB_PATH)
    con.row_factory = sqlite3.Row
    con.execute("PRAGMA synchronous = FULL")
    con.execute("PRAGMA foreign_keys = ON")
    try:
        with open(SCHEMA_PATH, encoding="utf-8") as f:
            con.executescript(f.read())
    except sqlite3.OperationalError as e:
        log.critical("La base %s tiene un esquema antiguo (%s). Muévela "
                     "(mv tostadora.db tostadora_v1.db) y reinicia.", DB_PATH, e)
        sys.exit(2)
    cols = {r[1] for r in con.execute("PRAGMA table_info(telemetria)")}
    if "device_id" not in cols:
        log.critical("La tabla telemetria es del esquema antiguo. Muévela y reinicia.")
        sys.exit(2)
    log.info("Base de datos lista: %s", DB_PATH)
    return con


def tocar_nodo(con, dev, ahora, seq=None, estado=None):
    con.execute("INSERT OR IGNORE INTO nodos (device_id) VALUES (?)", (dev,))
    con.execute("UPDATE nodos SET last_seen = ? WHERE device_id = ?", (ahora, dev))
    if seq is not None:
        con.execute("UPDATE nodos SET last_seq = MAX(COALESCE(last_seq, 0), ?) "
                    "WHERE device_id = ?", (seq, dev))
    if estado is not None:
        con.execute("UPDATE nodos SET estado = ?, ts_estado = ? WHERE device_id = ?",
                    (estado, ahora, dev))




def registrar_invalido(con, topic, payload, motivo):
    texto = payload.decode("utf-8", errors="replace")[:4096]
    log.warning("Trama inválida en %s: %s | %s", topic, motivo, texto[:80])
    try:
        with con:
            con.execute("INSERT INTO invalidos (ts_recepcion, topic, payload, motivo) "
                        "VALUES (?,?,?,?)", (int(time.time()), topic, texto, motivo))
    except sqlite3.Error as e:
        log.error("No se pudo registrar la trama inválida: %s", e)
        raise


# ── Procesamiento de un mensaje ────────────────────────────────────────────
def procesar(con, topic, payload):
    partes = topic.split("/")
    if len(partes) != 3 or partes[0] != "tostadora":
        raise ValueError("topic fuera del esquema proyecto/nodo/tipo")
    _, dev, tipo = partes
    ahora = int(time.time())

    if tipo == "estado":
        texto = payload.decode("utf-8", errors="replace").strip()
        if texto not in ("online", "offline"):
            raise ValueError("estado debe ser 'online' u 'offline'")
        with con:
            tocar_nodo(con, dev, ahora, estado=texto)
        log.info("Nodo %s -> %s", dev, texto)
        return

    if len(payload) > 1215:
        raise ValueError("payload supera 1215 bytes")
    d = json.loads(payload.decode("utf-8"), parse_constant=lambda x: (_ for _ in ()).throw(ValueError("JSON no finito")))   # JSONDecodeError y UnicodeDecodeError son ValueError

    if tipo == "telemetria":
        validar_telemetria(d, dev)
        nuevo = guardar_telemetria(con, dev, d, ahora, tocar_nodo, payload)
        if not nuevo:
            log.info("Duplicado ignorado: %s seq=%s", dev, d["seq"])
            return
        log.info("[TELEM] %s seq=%d T=%s°C %s", dev, d["seq"], d["temp_c"], d["estado"])

    elif tipo == "evento":
        validar_evento(d, dev)
        if guardar_evento(con, dev, d, ahora, tocar_nodo, payload):
            log.info("[EVENTO] %s seq=%d %s -> %s (%s°C)", dev, d["seq"], d["evento"],
                     d["estado"], d["temp_c"])
        else:
            log.info("Duplicado ignorado: %s seq=%s", dev, d["seq"])
    else:
        raise ValueError(f"tipo de topic desconocido: {tipo}")


# ── Callbacks MQTT ─────────────────────────────────────────────────────────
def on_connect(client, userdata, flags, reason_code, properties):
    if reason_code.is_failure:
        log.error("Conexión rechazada por el broker: %s", reason_code)
        return
    log.info("Conectado al broker (sesión persistente).")
    client.subscribe(TOPICS)
    client.publish("rpi/estado", "online", qos=1, retain=True)


def on_disconnect(client, userdata, disconnect_flags, reason_code, properties):
    if not _apagando:
        log.warning("Desconectado del broker (%s). Se reconectará solo.", reason_code)


def on_message(client, userdata, msg):
    con = userdata["con"]
    try:
        procesar(con, msg.topic, msg.payload)
    except ValueError as e:                 # trama inválida: se registra y se descarta
        try:
            registrar_invalido(con, msg.topic, msg.payload, str(e))
        except sqlite3.Error:
            logging.shutdown()
            os._exit(1)
    except sqlite3.Error as e:
        # Sin ACK: salimos para que systemd nos reinicie y el broker reenvíe el mensaje.
        log.critical("Error de base de datos: %s. Saliendo sin confirmar el mensaje.", e)
        logging.shutdown()
        os._exit(1)
    except Exception:                       # error inesperado: se registra y se sigue
        log.exception("Error inesperado procesando %s", msg.topic)
        logging.shutdown()
        os._exit(1)
    if msg.qos > 0:
        client.ack(msg.mid, msg.qos)        # ACK solo después de guardar


# ── Main ───────────────────────────────────────────────────────────────────
def main():
    global _apagando
    init_logging()
    con = abrir_db()

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=CLIENT_ID,
                         clean_session=False, manual_ack=True, userdata={"con": con})
    if MQTT_PASS:
        client.username_pw_set(MQTT_USER, MQTT_PASS)
    client.reconnect_delay_set(min_delay=1, max_delay=60)
    client.will_set("rpi/estado", "offline", qos=1, retain=True)
    client.on_connect = on_connect
    client.on_disconnect = on_disconnect
    client.on_message = on_message

    def apagar(sig, frame):
        global _apagando
        _apagando = True
        log.info("Cerrando receptor...")
        client.disconnect()

    signal.signal(signal.SIGINT, apagar)
    signal.signal(signal.SIGTERM, apagar)

    client.connect_async(MQTT_HOST, MQTT_PORT, keepalive=60)
    log.info("Receptor iniciado. Broker %s:%d, usuario %s", MQTT_HOST, MQTT_PORT, MQTT_USER)
    client.loop_forever()   # reconecta solo con backoff 1..60 s
    con.close()


if __name__ == "__main__":
    main()
