"""Pruebas locales con SQLite temporal y API ThingSpeak simulada."""
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

import app
import subscriber
from thingspeak_publisher import RemoteFailure, ThingSpeak, cycle

DEVICE = "tostadora-01"
START = 1796746000
SCHEMA = Path(__file__).with_name("schema.sql").read_text(encoding="utf-8")
FIELDS = ("device_id,seq,ts_origen,ts_recepcion,ts_fuente,tc_ok,temp_c,"
          "estado,modo,pwm_ptc,pwm_blw,pwm_mtr,t_trans_s,t_cfg_s,temp_amb_c")


class FakeChannel:
    channel = 77

    def __init__(self):
        self.entries = {}
        self.batches = []
        self.offline = False
        self.lose_response = False

    def feeds(self, first, last):
        if self.offline:
            raise RemoteFailure("Sin Internet")
        return list(self.entries.values())

    def send(self, updates):
        self.batches.append(updates)
        for update in updates:
            key = update["created_at"]
            self.entries.setdefault(key, update | {"entry_id": len(self.entries) + 1})
        if self.lose_response:
            raise RemoteFailure("Respuesta perdida tras aceptar")


class GatewayTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.db = Path(directory.name) / "test.db"
        self.con = sqlite3.connect(self.db)
        self.con.row_factory = sqlite3.Row
        self.con.executescript(SCHEMA)
        self.addCleanup(self.con.close)
        self.remote = FakeChannel()

    def insert(self, seq, epoch):
        with self.con:
            self.con.execute(f"INSERT INTO telemetria({FIELDS}) VALUES ({','.join('?' * 15)})",
                             (DEVICE, seq, epoch, START+10, "rtc" if epoch else "none",
                              1, 25.25, "STANDBY", 0, 0, 0, 0, 0, 540, 24.65))

    def confirmed_count(self):
        return self.con.execute("SELECT COUNT(*) FROM thingspeak_entregas WHERE estado='confirmado'").fetchone()[0]

    def test_offline_and_restart_after_lost_http_response(self):
        self.remote.offline = True
        for seq in range(1, 151):
            self.insert(seq, START + 2 * seq)
        with self.assertRaises(RemoteFailure):
            cycle(self.con, self.remote, DEVICE)
        self.assertEqual(self.confirmed_count(), 0)
        self.remote.offline = False
        self.remote.lose_response = True
        with self.assertRaises(RemoteFailure):
            cycle(self.con, self.remote, DEVICE)
        self.assertEqual(self.confirmed_count(), 0)
        self.con.close()
        self.con = sqlite3.connect(self.db)
        self.con.row_factory = sqlite3.Row
        self.addCleanup(self.con.close)
        cycle(self.con, self.remote, DEVICE)
        self.assertEqual(self.confirmed_count(), 150)
        self.assertEqual(len(self.remote.batches), 1)
        self.assertEqual(len(self.remote.entries), 150)
        self.assertTrue(all(b["created_at"].endswith("Z") for b in self.remote.batches[0]))

    def test_duplicate_timestamp_and_invalid_clock(self):
        self.insert(1, START)
        self.insert(2, START)
        self.insert(3, 0)
        cycle(self.con, self.remote, DEVICE)
        cycle(self.con, self.remote, DEVICE)
        self.assertEqual(self.confirmed_count(), 1)
        self.assertEqual(self.con.execute("SELECT COUNT(*) FROM thingspeak_entregas WHERE estado='conflicto'").fetchone()[0], 1)
        self.assertEqual(len(self.remote.batches[0]), 1)

    def test_thing_speak_responses(self):
        session = Mock()
        remote = ThingSpeak(session, 77, "test", None)
        for code, value in [(401, {}), (429, {}), (200, 0)]:
            response = session.request.return_value
            response.status_code, response.headers, response.json.return_value = code, {}, value
            with self.assertRaises(RemoteFailure):
                remote.send([])
        response.status_code, response.json.return_value = 202, {"success": True}
        remote.send([])
        self.assertEqual(self.confirmed_count(), 0)

    def test_api_closed_open_and_incremental(self):
        client = app.app.test_client()
        with patch.object(app, "DB", str(self.db) + ".ausente"):
            self.assertEqual(client.get("/").status_code, 200)
            self.assertEqual(client.get("/api/datos").status_code, 503)
            with client.get("/static/dashboard.js") as response:
                self.assertEqual(response.status_code, 200)
        with patch.object(app, "DB", self.db), patch.object(app, "CHANNEL", 77):
            self.assertEqual(client.get("/api/datos").json["muestras"], [])
            self.assertEqual(client.get("/api/datos?desde_id=0%20OR%201").status_code, 400)
            self.insert(1, START)
            with self.con:
                self.con.execute("UPDATE telemetria SET temp_c=0,tc_ok=0 WHERE seq=1")
            self.assertIsNone(client.get("/api/datos").json["muestras"][0]["temp_c"])
            for seq in range(2, 70):
                self.insert(seq, START+seq)
            first = client.get("/api/datos").json
            self.assertEqual(len(first["muestras"]), 50)
            self.assertEqual(first["nube"]["pendientes"], 69)
            self.insert(70, START-2)  # llegada histórica posterior
            new = client.get("/api/datos", query_string={"desde_id": first["siguiente_id"]}).json
            self.assertEqual([m["seq"] for m in new["muestras"]], [70])
            self.assertEqual(client.get("/api/datos?desde_id=70").json["muestras"], [])

    def test_local_subscriber_accepts_v1_and_deduplicates(self):
        v1 = dict(ver=1, device_id=DEVICE, seq=1, ts=START, ts_fuente="rtc", temp_c=25.0,
                  tc_ok=True, peso_g=0, estado="STANDBY", modo=0, pwm_ptc=0, pwm_blw=0,
                  pwm_mtr=0, volt_v=0, corr_a=0, pot_w=0, t_trans_s=0, t_cfg_s=540)
        for _ in range(2):
            subscriber.procesar(self.con, f"tostadora/{DEVICE}/telemetria", json.dumps(v1).encode())
        self.assertEqual(self.con.execute("SELECT COUNT(*) FROM telemetria").fetchone()[0], 1)

    def test_wal_survives_process_exit(self):
        script = """import os,sqlite3,sys
c=sqlite3.connect(sys.argv[1])
c.execute("PRAGMA synchronous=FULL")
with c:
    c.execute("INSERT INTO nodos(device_id) VALUES ('crash-test')")
os._exit(19)
"""
        child = subprocess.run([sys.executable, "-c", script, str(self.db)], check=False)
        self.assertEqual(child.returncode, 19)
        self.assertEqual(self.con.execute("PRAGMA integrity_check").fetchone()[0], "ok")
        self.assertIsNotNone(self.con.execute("SELECT 1 FROM nodos WHERE device_id='crash-test'").fetchone())


if __name__ == "__main__":
    unittest.main()
