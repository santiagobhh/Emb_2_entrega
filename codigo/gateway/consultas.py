#!/usr/bin/env python3
"""
consultas.py — Consultas preparadas y exportación CSV sobre tostadora.db (solo lectura).

Ejemplos:
  python3 consultas.py ultimo
  python3 consultas.py nodos
  python3 consultas.py maximo --minutos 60
  python3 consultas.py horas --limite 24
  python3 consultas.py rango --desde "2026-12-01 00:00" --hasta "2026-12-01 23:59"
  python3 consultas.py desfase
  python3 consultas.py huecos
  python3 consultas.py exportar --tabla telemetria --salida datos.csv --desde "2026-12-01 00:00"
Las fechas se escriben en hora local; la base guarda epoch UTC.
"""
import argparse
import csv
import os
import sqlite3
import sys
import time

BASE = os.path.dirname(os.path.abspath(__file__))
DB = os.environ.get("TOSTADORA_DB", os.path.join(BASE, "tostadora.db"))

LOCAL = "datetime({c}, 'unixepoch', 'localtime')"

SQL = {
    "ultimo": """
        SELECT t.device_id, datetime(t.ts_origen,'unixepoch','localtime') AS hora,
               t.seq, t.ver, CASE WHEN t.tc_ok=1 THEN t.temp_c END AS temp_c, t.peso_g, t.estado, t.pot_w, t.pot_est_w, t.energia_est_wh, t.temp_rtc_c, t.temp_amb_c, t.presion_hpa, t.humedad_pct, t.sd_ok, t.alarmas
        FROM telemetria t
        JOIN (SELECT device_id, MAX(seq) AS s FROM telemetria GROUP BY device_id) m
          ON m.device_id = t.device_id AND m.s = t.seq""",
    "nodos": """
        SELECT device_id, estado, datetime(last_seen,'unixepoch','localtime') AS last_seen,
               last_seq, datetime(ts_estado,'unixepoch','localtime') AS desde
        FROM nodos""",
    "maximo": """
        SELECT device_id, COUNT(*) AS muestras, MAX(CASE WHEN tc_ok=1 THEN temp_c END) AS temp_max,
               ROUND(AVG(CASE WHEN tc_ok=1 THEN temp_c END),1) AS temp_media, MAX(pot_w) AS pot_max
        FROM telemetria WHERE ts_recepcion >= ? AND device_id = ? GROUP BY device_id""",
    "horas": """
        SELECT strftime('%Y-%m-%d %H:00', ts_origen, 'unixepoch', 'localtime') AS hora,
               COUNT(*) AS muestras, ROUND(AVG(CASE WHEN tc_ok=1 THEN temp_c END),1) AS temp_media,
               MAX(CASE WHEN tc_ok=1 THEN temp_c END) AS temp_max, ROUND(AVG(pot_w),1) AS pot_media
        FROM telemetria WHERE device_id = ? AND ts_fuente != 'none' AND ts_origen > 0
        GROUP BY hora ORDER BY hora DESC LIMIT ?""",
    "rango": """
        SELECT datetime(ts_origen,'unixepoch','localtime') AS hora, seq, CASE WHEN tc_ok=1 THEN temp_c END AS temp_c, peso_g, estado, pot_w, pot_est_w, temp_amb_c, presion_hpa, humedad_pct
        FROM telemetria WHERE device_id = ? AND ts_origen BETWEEN ? AND ?
        ORDER BY ts_origen""",
    "desfase": """
        SELECT COUNT(*) AS muestras,
               ROUND(AVG(ts_recepcion - ts_origen), 2) AS desfase_medio_s,
               MIN(ts_recepcion - ts_origen) AS minimo_s,
               MAX(ts_recepcion - ts_origen) AS maximo_s
        FROM telemetria
        WHERE device_id = ? AND ts_fuente != 'none' AND ts_origen > 0 AND (ts_recepcion - ts_origen) BETWEEN -5 AND ?""",
    "huecos": """
        SELECT seq_ant + 1 AS desde_seq, seq - 1 AS hasta_seq, seq - seq_ant - 1 AS faltan
        FROM (SELECT seq, LAG(seq) OVER (ORDER BY seq) AS seq_ant
              FROM (SELECT seq FROM telemetria WHERE device_id = ?
                    UNION SELECT seq FROM eventos WHERE device_id = ?))
        WHERE seq_ant IS NOT NULL AND seq - seq_ant > 1""",
    "resumen_seq": """
        SELECT (SELECT COUNT(*) FROM telemetria WHERE device_id = ?) AS telemetria,
               (SELECT COUNT(*) FROM eventos WHERE device_id = ?) AS eventos,
               (SELECT MIN(seq) FROM telemetria WHERE device_id = ?) AS seq_min,
               (SELECT MAX(seq) FROM telemetria WHERE device_id = ?) AS seq_max""",
}

EXPORT = {
    "telemetria": ("SELECT datetime(ts_origen,'unixepoch') AS ts_utc, * FROM telemetria "
                   "WHERE device_id = ? AND ts_origen BETWEEN ? AND ? ORDER BY seq"),
    "eventos": ("SELECT datetime(ts_origen,'unixepoch') AS ts_utc, * FROM eventos "
                "WHERE device_id = ? AND ts_origen BETWEEN ? AND ? ORDER BY seq"),
}


def a_epoch(texto, defecto):
    if not texto:
        return defecto
    return int(time.mktime(time.strptime(texto, "%Y-%m-%d %H:%M")))


def imprimir(filas):
    if not filas:
        print("(sin resultados)")
        return
    cols = filas[0].keys()
    ancho = {c: max(len(str(c)), *(len(str(f[c])) for f in filas)) for c in cols}
    print("  ".join(str(c).ljust(ancho[c]) for c in cols))
    print("  ".join("-" * ancho[c] for c in cols))
    for f in filas:
        print("  ".join(str(f[c]).ljust(ancho[c]) for c in cols))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("accion", choices=["ultimo", "nodos", "maximo", "horas", "rango",
                                      "desfase", "huecos", "exportar"])
    p.add_argument("--device", default=os.environ.get("DEVICE_ID", "tostadora-01"))
    p.add_argument("--minutos", type=int, default=60)
    p.add_argument("--limite", type=int, default=24)
    p.add_argument("--max-seg", type=int, default=30,
                   help="desfase: ignora datos atrasados reenviados (más de N s)")
    p.add_argument("--desde")
    p.add_argument("--hasta")
    p.add_argument("--tabla", choices=list(EXPORT), default="telemetria")
    p.add_argument("--salida", default="exportacion.csv")
    a = p.parse_args()

    con = sqlite3.connect(f"file:{DB}?mode=ro", uri=True)
    con.row_factory = sqlite3.Row
    desde = a_epoch(a.desde, 0)
    hasta = a_epoch(a.hasta, 4102444800)

    if a.accion == "ultimo":
        filas = con.execute(SQL["ultimo"]).fetchall()
    elif a.accion == "nodos":
        filas = con.execute(SQL["nodos"]).fetchall()
    elif a.accion == "maximo":
        filas = con.execute(SQL["maximo"], (int(time.time()) - a.minutos * 60, a.device)).fetchall()
    elif a.accion == "horas":
        filas = con.execute(SQL["horas"], (a.device, a.limite)).fetchall()
    elif a.accion == "rango":
        filas = con.execute(SQL["rango"], (a.device, desde, hasta)).fetchall()
    elif a.accion == "desfase":
        filas = con.execute(SQL["desfase"], (a.device, a.max_seg)).fetchall()
    elif a.accion == "huecos":
        print("Resumen:")
        imprimir(con.execute(SQL["resumen_seq"], (a.device,) * 4).fetchall())
        print("\nHuecos de seq (posibles por descartes, cortes o pendientes):")
        filas = con.execute(SQL["huecos"], (a.device, a.device)).fetchall()
    else:  # exportar
        filas = con.execute(EXPORT[a.tabla], (a.device, desde, hasta)).fetchall()
        with open(a.salida, "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            if filas:
                w.writerow(filas[0].keys())
                w.writerows([tuple(r) for r in filas])
        print(f"{len(filas)} filas exportadas a {a.salida}")
        return
    imprimir(filas)


if __name__ == "__main__":
    try:
        main()
    except sqlite3.OperationalError as e:
        sys.exit(f"Error de base de datos: {e}")
