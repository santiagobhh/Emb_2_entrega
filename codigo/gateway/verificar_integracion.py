"""Coteja SQLite y una lectura real de ThingSpeak sin modificar el canal."""
import argparse
from contextlib import closing
import csv
import os
import sqlite3
import time

import requests

from thingspeak_publisher import (DB, DEVICE, FIRST_VALID, LAST_VALID, RemoteFailure,
                                 ThingSpeak, index_feeds, make_update, same_values)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("primera_seq", type=int)
    parser.add_argument("ultima_seq", type=int)
    parser.add_argument("--restaurado-epoch", type=int,
                        help="Hora UTC de regreso de Internet, anotada con date +%%s")
    parser.add_argument("--csv", default="evidencia_thingspeak.csv")
    args = parser.parse_args()
    channel = os.getenv("THINGSPEAK_CHANNEL_ID", "")
    if not channel.isdecimal() or int(channel) <= 0:
        parser.error("Configura THINGSPEAK_CHANNEL_ID.")
    if not 0 <= args.primera_seq <= args.ultima_seq:
        parser.error("Intervalo de secuencias inválido.")
    try:
        with closing(sqlite3.connect(DB.as_uri() + "?mode=ro", uri=True, timeout=3)) as con:
            con.row_factory = sqlite3.Row
            integrity = "\n".join(row[0] for row in con.execute("PRAGMA integrity_check"))
            rows = con.execute("""SELECT * FROM telemetria WHERE device_id=?
                                  AND seq BETWEEN ? AND ? ORDER BY seq""",
                               (DEVICE, args.primera_seq, args.ultima_seq)).fetchall()
    except sqlite3.Error as exc:
        raise SystemExit(f"No se pudo consultar SQLite: {exc}") from None
    if not rows or integrity != "ok":
        raise SystemExit(f"Prueba inválida: filas={len(rows)}, integrity_check={integrity}")

    times = [r["ts_origen"] for r in rows if FIRST_VALID <= r["ts_origen"] <= LAST_VALID]
    remote = {}
    if times:
        with requests.Session() as session:
            client = ThingSpeak(session, int(channel), "", os.getenv("THINGSPEAK_READ_KEY"))
            try:
                remote = index_feeds(client.feeds(min(times) - 1, max(times) + 1))
            except RemoteFailure as exc:
                raise SystemExit(str(exc)) from None
    confirmed = 0
    with open(args.csv, "w", encoding="utf-8", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(("device_id", "seq", "hora_origen_utc", "entry_id", "resultado"))
        for row in rows:
            if not FIRST_VALID <= row["ts_origen"] <= LAST_VALID or row["ts_fuente"] == "none":
                writer.writerow((DEVICE, row["seq"], "", "", "sin hora válida"))
                continue
            update = make_update(row)
            feed = remote.get(row["ts_origen"])
            match = bool(feed and feed.get("status") == update["status"] and same_values(update, feed))
            confirmed += match
            writer.writerow((DEVICE, row["seq"], update["created_at"],
                             feed["entry_id"] if feed else "", "coincide" if match else "sin coincidencia"))
    elapsed = f", puesta al día observada ≤ {int(time.time()) - args.restaurado_epoch} s" \
        if args.restaurado_epoch is not None and confirmed == len(rows) else ""
    print(f"SQLite={len(rows)}, ThingSpeak coincidentes={confirmed}, integrity_check={integrity}{elapsed}")
    return 0 if confirmed == len(rows) else 1


if __name__ == "__main__":
    raise SystemExit(main())
