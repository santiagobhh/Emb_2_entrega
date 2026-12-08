#!/usr/bin/env python3
"""
Dashboard web de la Tostadora IoT. Lee las tramas v1/v2 desde SQLite.
"""
import os
import sqlite3
import time
from contextlib import closing
from pathlib import Path

import paho.mqtt.publish as publish
from flask import Flask, jsonify, render_template_string, request

BASE = os.path.dirname(os.path.abspath(__file__))
DB = os.environ.get("TOSTADORA_DB", os.path.join(BASE, "tostadora.db"))
DEVICE_ID = os.environ.get("DEVICE_ID", "tostadora-01")
CHANNEL = int(os.environ.get("THINGSPEAK_CHANNEL_ID", "") or "0")
MQTT_HOST = os.environ.get("MQTT_HOST", "127.0.0.1")
DASH_USER = os.environ.get("DASH_USER", "dashboard")
DASH_PASS = os.environ.get("DASH_PASS")
TOPIC_CMD = f"tostadora/{DEVICE_ID}/comando"
COMANDOS = {"START", "STOP", "PAUSE", "MODE"}
EDAD_MAX_S = 10
ADELANTO_MAX_S = 5
FASES = {
    "STANDBY": "En espera", "PREHEATING": "Precalentando",
    "CHARGING": "Esperando carga", "ROASTING": "Tostando",
    "PAUSED": "En pausa", "COOLDOWN": "Enfriando", "EMERGENCY": "Emergencia",
}
MODOS = {0: "Bajo", 1: "Medio", 2: "Alto", 3: "Manual"}

app = Flask(__name__)

TEMPLATE = """
<!DOCTYPE html>
<html lang="es">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Tostadora IoT</title>
  <style>
    body { font-family: monospace; background:#1a1a2e; color:#eee; padding:20px; }
    h1   { color:#e94560; }
    .card { background:#16213e; border-radius:8px; padding:15px; margin:10px 0; }
    .val  { font-size:2em; color:#e94560; }
    .grid { display:grid; grid-template-columns:repeat(auto-fit,minmax(150px,1fr)); gap:10px; }
    button { background:#e94560; color:#fff; border:none; padding:10px 20px;
             border-radius:5px; cursor:pointer; margin:5px; font-size:1em; }
    button:hover { background:#c73652; }
    table { width:100%; border-collapse:collapse; }
    th,td { padding:6px; text-align:left; border-bottom:1px solid #333; }
    .on { color:#4caf50; } .off { color:#e94560; }
    .table-wrap { overflow-x:auto; }
    canvas { width:100%; height:230px; display:block; }
  </style>
</head>
<body>
  <h1>☕ Tostadora IoT</h1>
  <div class="card" aria-live="polite">
    <strong id="estado-web">Conectando…</strong>
    <span id="ultima-actualizacion"></span>
    <p id="cola-nube"></p>
  </div>

  <div id="panel"><!--inicio-panel-->
  <div class="card">
    Nodo <b>{{ dev }}</b>:
    <b class="{{ 'on' if conexion == 'online' else 'off' }}">
      {{ {'online': 'Conectado', 'offline': 'Desconectado'}.get(conexion, 'Conexión desconocida') }}
    </b>
    {% if nodo and nodo.last_seen %} · último mensaje recibido {{ visto }}{% endif %}
  </div>

  {% if t %}
  <div class="card">
    <b>{{ 'Proceso actual' if actualidad == 'reciente' else 'Última muestra registrada' }}</b>
    <p class="{{ 'on' if actualidad == 'reciente' else 'off' }}">{{ aviso }}</p>
    <small>Muestra #{{ t.seq }} · {{ hora }} · fuente {{ t.ts_fuente }}
      {% if edad is not none and edad >= 0 %} · hace {{ edad }} s{% endif %}
    </small>
    <div class="grid">
      <div class="card"><small>Estado reportado</small><div class="val">{{ fase }}</div></div>
      <div class="card"><small>Modo</small><div class="val">{{ modo }}</div></div>
      {% for nombre, valor in tiempos %}
      <div class="card"><small>{{ nombre }}</small><div class="val">{{ valor|duracion }}</div></div>
      {% endfor %}
      {% if t.paso is not none %}
      <div class="card"><small>Paso</small><div class="val">{{ t.paso }}</div></div>
      {% endif %}
    </div>
  </div>

<h2>Condiciones ambientales - BME280</h2>
<div class="grid">
{% for campo, nombre, unidad in [
    ('temp_amb_c', 'Temperatura ambiente', 'C'),
    ('presion_hpa', 'Presion atmosferica', 'hPa'),
    ('humedad_pct', 'Humedad relativa', '%')
] %}
<div class="card">
    <small>{{ nombre }}</small>
    <div class="val">
        {{ ('%.2f'|format(t[campo]))
           if t[campo] is not none else 'Sin dato' }}
        {{ unidad if t[campo] is not none else '' }}
    </div>
</div>
{% endfor %}
</div>
<h2>Variables de tostion</h2>
  <div class="grid">
    <div class="card"><small>Temperatura</small><div class="val">{{ ("%.1f"|format(t.temp_c)) if t.temp_c is not none and t.tc_ok else "Sin dato" }}°C</div></div>
    <div class="card"><small>PTC</small><div class="val">{{ t.pwm_ptc }}%</div></div>
    <div class="card"><small>Blower</small><div class="val">{{ t.pwm_blw }}%</div></div>
    <div class="card"><small>Potencia medida (historica)</small><div class="val">{{ ("%.0f"|format(t.pot_w)) if t.pot_w is not none else "Sin dato" }}W</div></div>
  </div>
  <div class="card"><b>Telemetría ampliada</b><div class="grid">
{% for key,label,unit in extras %}
<div class="card"><small>{{ label }}</small><div class="val">{{ t[key] if t[key] is not none else 'Sin dato' }} {{ unit if t[key] is not none else '' }}</div></div>
{% endfor %}</div></div>
  {% else %}
  <div class="card">Sin datos aún. Esperando ESP32...</div>
  {% endif %}
  <!--fin-panel--></div>

  <section class="card">
    <h2>Últimas 50 muestras</h2>
    <div class="table-wrap">
    <table>
      <thead><tr><th>Hora de captura</th><th>Seq</th><th>Estado</th><th>Cámara (°C)</th>
      <th>Ambiente (°C)</th><th>Humedad (%)</th><th>Presión (hPa)</th></tr></thead>
      <tbody id="muestras"></tbody>
    </table>
    </div>
  </section>

  <section class="card">
    <h2>Temperatura de cámara y ambiente</h2>
    <p><span style="color:#ff8398">■ Cámara</span> · <span style="color:#7ccee7">■ Ambiente</span></p>
    <canvas id="grafica" width="800" height="230" role="img"
            aria-label="Gráfica temporal de temperaturas en grados Celsius"></canvas>
  </section>

  <div class="card">
    <b>Comandos</b><br>
    <button onclick="cmd('START')">▶ START</button>
    <button onclick="cmd('STOP')">⏹ STOP</button>
    <button onclick="cmd('PAUSE')">⏸ PAUSE</button>
    <button onclick="cmd('MODE')">🔄 MODE</button>
  </div>

  <div class="card">
    <b>Últimos eventos</b>
    <table>
      <tr><th>Hora</th><th>Evento</th><th>Estado</th><th>Temp</th></tr>
      <tbody id="eventos"></tbody>
    </table>
  </div>

  <script src="{{ url_for('static', filename='dashboard.js') }}" defer></script>
</body>
</html>
"""
_inicio, _resto = TEMPLATE.split("<!--inicio-panel-->", 1)
PANEL, _fin = _resto.split("<!--fin-panel-->", 1)
PAGINA = _inicio + _fin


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
    return render_template_string(PAGINA)


def render_panel(t, nodo):
    actualidad, aviso, edad = actualidad_muestra(t, nodo, int(time.time()))
    return render_template_string(
        PANEL, dev=DEVICE_ID, t=t, nodo=nodo,
        extras=[('ver', 'Versión MQTT', ''), ('volt_v', 'volt v', ''), ('corr_a', 'corr a', ''), ('pwm_mtr', 'pwm mtr', ''), ('temp_obj_c', 'Temperatura objetivo', '°C'), ('temp_precal_c', 'Objetivo de precalentamiento', '°C'), ('pot_est_w', 'Potencia estimada', 'W'), ('energia_est_wh', 'Energia estimada', 'Wh'), ('ptc_activo', 'ptc activo', ''), ('emergencia', 'Emergencia', ''), ('alarmas', 'Máscara de alarmas', ''), ('pwm_raw', 'pwm raw', ''), ('ina_ok', 'ina ok', ''), ('rtc_ok', 'rtc ok', ''), ('rtc_osf', 'rtc osf', ''), ('temp_rtc_c', 'temp rtc c', ''), ('oled_ok', 'oled ok', ''), ('wifi_ok', 'wifi ok', ''), ('wifi_ip', 'wifi ip', ''), ('mqtt_ok', 'mqtt ok', ''), ('sd_ok', 'sd ok', ''), ('perfiles', 'perfiles', ''), ('sd', 'sd', ''), ('puback', 'puback', ''), ('pila_b', 'pila b', '')],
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


@app.route("/comando/<cmd>", methods=["POST"])
def comando(cmd):
    cmd = cmd.upper()
    if cmd not in COMANDOS:
        return jsonify({"ok": False, "error": "Comando no válido"}), 400
    auth = {"username": DASH_USER, "password": DASH_PASS} if DASH_PASS else None
    try:
        publish.single(TOPIC_CMD, cmd, hostname=MQTT_HOST, qos=1, auth=auth)
        return jsonify({"ok": True})
    except Exception as e:
        return jsonify({"ok": False, "error": str(e)}), 500


if __name__ == "__main__":
    app.run(host="0.0.0.0", port=5000, debug=False)
