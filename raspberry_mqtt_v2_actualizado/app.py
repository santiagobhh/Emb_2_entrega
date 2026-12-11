#!/usr/bin/env python3
"""
Dashboard web de la Tostadora IoT. Lee las tramas v1/v2 desde SQLite.
"""
import os
import sqlite3
import time
from contextlib import closing
from pathlib import Path

from flask import Flask, jsonify, render_template, request

BASE = os.path.dirname(os.path.abspath(__file__))
DB = os.environ.get("TOSTADORA_DB", os.path.join(BASE, "tostadora.db"))
DEVICE_ID = os.environ.get("DEVICE_ID", "tostadora-01")
CHANNEL = int(os.environ.get("THINGSPEAK_CHANNEL_ID", "") or "0")
EDAD_MAX_S = 10
ADELANTO_MAX_S = 5
FASES = {
    "STANDBY": "En espera", "PREHEATING": "Precalentando",
    "CHARGING": "Esperando carga", "ROASTING": "Tostando",
    "PAUSED": "En pausa", "COOLDOWN": "Enfriando", "EMERGENCY": "Emergencia",
}
MODOS = {0: "Bajo", 1: "Medio", 2: "Alto", 3: "Manual"}

app = Flask(__name__)

def get_db():
    con = sqlite3.connect(Path(DB).resolve().as_uri() + "?mode=ro", uri=True, timeout=1)
    con.row_factory = sqlite3.Row
    return con


def hora_local(epoch):
    if not epoch:
        return "sin hora"
    try:
        return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(epoch))
    except (OverflowError, OSError, ValueError):
        return "hora fuera de rango"


@app.template_filter("duracion")
def duracion(segundos):
    if segundos is None:
        return "Sin dato"
    minutos, segundos = divmod(segundos, 60)
    return f"{minutos:02d}:{segundos:02d}"


def actualidad_muestra(t, nodo, ahora):
    if not t:
        return "sin_muestra", "", None
    if not t["ts_origen"] or t["ts_fuente"] not in ("rtc", "sntp"):
        return "sin_hora", "Hora de origen sin sincronizar. Vigencia desconocida.", None

    edad = ahora - t["ts_origen"]
    demora = t["ts_recepcion"] - t["ts_origen"]
    if min(edad, demora) < -ADELANTO_MAX_S:
        return "reloj", "Revisar reloj. La hora de origen está adelantada.", edad
    if max(edad, demora) > EDAD_MAX_S:
        return "historica", "Muestra histórica o atrasada.", edad
    if not nodo or nodo["estado"] != "online":
        return "sin_enlace", "Estado actual sin confirmar.", edad
    if not nodo["ts_estado"]:
        return "sin_enlace", "Sin hora de conexión confirmada.", edad
    if min(t["ts_origen"], t["ts_recepcion"]) < nodo["ts_estado"]:
        return "historica", "Muestra anterior al último aviso de conexión.", edad
    return "reciente", "Medición reciente del ESP32.", edad


def tiempos_proceso(t):
    estado = t["estado"]
    if estado == "COOLDOWN":
        return [("Enfriamiento restante", t["t_enfr_s"])]
    if estado == "CHARGING":
        return [("Precalentamiento transcurrido", t["t_trans_s"])]
    if estado == "PREHEATING" or (estado == "PAUSED" and t["paso"] == 1):
        return [("Precalentamiento transcurrido", t["t_trans_s"]),
                ("Referencia de precalentamiento", t["t_cfg_s"])]
    if estado in ("ROASTING", "PAUSED"):
        return [("Transcurrido", t["t_trans_s"]), ("Configurado", t["t_cfg_s"]),
                ("Restante", t["t_rest_s"])]
    if estado == "STANDBY":
        return [("Configurado para la próxima tostión", t["t_cfg_s"])]
    return []


@app.route("/")
def index():
    return render_template("dashboard.html")


def render_panel(t, nodo):
    actualidad, aviso, edad = actualidad_muestra(t, nodo, int(time.time()))
    return render_template(
        "panel.html", dev=DEVICE_ID, t=t, nodo=nodo, fases=FASES,
        conexion=nodo["estado"] if nodo else "desconocido",
        actualidad=actualidad, aviso=aviso, edad=edad,
        fase=FASES.get(t["estado"], t["estado"]) if t else None,
        modo=MODOS.get(t["modo"], t["modo"]) if t else None,
        tiempos=tiempos_proceso(t) if t else [],
        hora=hora_local(t["ts_origen"]) if t else "",
        visto=hora_local(nodo["last_seen"]) if nodo else "")


@app.errorhandler(sqlite3.Error)
def base_indisponible(error):
    app.logger.warning("SQLite temporalmente indisponible: %s", error)
    return jsonify(error="Base de datos temporalmente indisponible"), 503


@app.route("/api/datos")
def api_datos():
    raw = request.args.get("desde_id", "0")
    if not raw.isascii() or not raw.isdecimal() or len(raw) > 19 or int(raw) > 2**63 - 1:
        return jsonify(error="desde_id inválido"), 400
    cursor = int(raw)
    columns = """id,seq,ts_origen,ts_recepcion,estado,
                 CASE WHEN tc_ok=1 THEN temp_c END AS temp_c,temp_amb_c,humedad_pct,presion_hpa"""
    with closing(get_db()) as con:
        con.execute("BEGIN")
        t = con.execute("SELECT * FROM telemetria WHERE device_id=? ORDER BY seq DESC LIMIT 1",
                        (DEVICE_ID,)).fetchone()
        nodo = con.execute("SELECT * FROM nodos WHERE device_id=?", (DEVICE_ID,)).fetchone()
        eventos = con.execute(
            """SELECT ts_origen, evento, estado, temp_c FROM eventos
               WHERE device_id=? ORDER BY seq DESC LIMIT 10""", (DEVICE_ID,)).fetchall()
        if cursor:
            muestras = con.execute(f"""SELECT {columns} FROM telemetria
                WHERE device_id=? AND id>? ORDER BY id LIMIT 200""", (DEVICE_ID, cursor)).fetchall()
        else:
            muestras = con.execute(f"""SELECT {columns} FROM telemetria
                WHERE device_id=? ORDER BY id DESC LIMIT 50""", (DEVICE_ID,)).fetchall()
        nube = con.execute(
            """SELECT COUNT(CASE WHEN e.estado IS NULL
                                  AND t.ts_origen BETWEEN 1704067200 AND 4102444799
                                  AND t.ts_fuente IN ('rtc','sntp') THEN 1 END) AS pendientes,
                      COUNT(CASE WHEN t.ts_origen NOT BETWEEN 1704067200 AND 4102444799
                                  OR t.ts_fuente NOT IN ('rtc','sntp') THEN 1 END) AS sin_hora,
                      COUNT(CASE WHEN e.estado = 'conflicto' THEN 1 END) AS conflictos
               FROM telemetria t LEFT JOIN thingspeak_entregas e ON e.canal=? AND e.telemetria_id=t.id
               WHERE t.device_id=?""", (CHANNEL, DEVICE_ID)).fetchone()
    return jsonify(muestras=[dict(m) for m in muestras], siguiente_id=max([cursor] + [m["id"] for m in muestras]),
                   eventos=[dict(e) for e in eventos], panel=render_panel(t, nodo), nube=dict(nube))


@app.route("/api/telemetria")
def api_telem():
    with closing(get_db()) as con:
        rows = con.execute("SELECT * FROM telemetria WHERE device_id = ? ORDER BY seq DESC LIMIT 60",
                           (DEVICE_ID,)).fetchall()
    return jsonify([dict(r) for r in rows])


@app.route("/api/nodos")
def api_nodos():
    with closing(get_db()) as con:
        rows = con.execute("SELECT * FROM nodos").fetchall()
    return jsonify([dict(r) for r in rows])


if __name__ == "__main__":
    app.run(host="0.0.0.0", port=5000, debug=False)
