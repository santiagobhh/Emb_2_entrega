"""Publicador independiente con recuperación basada en SQLite y ThingSpeak."""
from contextlib import closing
from datetime import datetime, timezone
from decimal import Decimal, InvalidOperation
import logging
import os
from pathlib import Path
import sqlite3
import time

import requests

BASE = Path(__file__).resolve().parent
DB = Path(os.getenv("TOSTADORA_DB", BASE / "tostadora.db")).resolve()
DEVICE = os.getenv("DEVICE_ID", "tostadora-01")
FIELDS = ("temp_c", "temp_amb_c", "humedad_pct", "presion_hpa",
          "pwm_ptc", "pwm_blw", "pot_est_w", "t_trans_s")
BATCH_LIMIT = 960
READ_LIMIT = 8000
INTERVAL_S = 15
FIRST_VALID = 1704067200
LAST_VALID = 4102444799
TIMEOUT = (4, 12)
LOG = logging.getLogger("cloud")


class RemoteFailure(Exception):
    def __init__(self, message, wait=0):
        super().__init__(message)
        self.wait = wait


def utc_iso(epoch):
    return datetime.fromtimestamp(epoch, timezone.utc).isoformat().replace("+00:00", "Z")


def pending(con, channel, device):
    return con.execute(
        """SELECT t.* FROM telemetria t
           LEFT JOIN thingspeak_entregas e ON e.canal=? AND e.telemetria_id=t.id
           WHERE t.device_id=? AND t.ts_origen BETWEEN ? AND ?
             AND t.ts_fuente IN ('rtc','sntp') AND e.telemetria_id IS NULL
           ORDER BY t.ts_origen, t.seq LIMIT ?""",
        (channel, device, FIRST_VALID, LAST_VALID, BATCH_LIMIT),
    ).fetchall()


def make_update(row):
    update = {"created_at": utc_iso(row["ts_origen"]),
              "status": f'{row["device_id"]}:{row["seq"]}'}
    for number, column in enumerate(FIELDS, start=1):
        value = row[column]
        if value is not None and (column != "temp_c" or row["tc_ok"]):
            update[f"field{number}"] = value
    return update


class ThingSpeak:
    def __init__(self, session, channel, write_key, read_key):
        self.session = session
        self.channel = channel
        self.write_key = write_key
        self.read_key = read_key
        self.url = f"https://api.thingspeak.com/channels/{channel}"

    def request(self, method, endpoint, **kwargs):
        try:
            response = self.session.request(method, self.url + endpoint,
                                            timeout=TIMEOUT, allow_redirects=False, **kwargs)
        except requests.RequestException:
            # La URL de lectura contiene una credencial. No registrar la excepción cruda.
            raise RemoteFailure("ThingSpeak inaccesible o tiempo de espera agotado") from None
        if response.status_code == 429:
            retry = response.headers.get("Retry-After", "")
            raise RemoteFailure("ThingSpeak HTTP 429, límite de frecuencia",
                                int(retry) if retry.isdecimal() else 60)
        if response.status_code in (401, 403):
            raise RemoteFailure(f"ThingSpeak HTTP {response.status_code}, revisar canal y permisos", 60)
        if response.status_code not in (200, 202):
            raise RemoteFailure(f"ThingSpeak HTTP {response.status_code}")
        try:
            return response.json()
        except ValueError:
            if method == "POST" and response.status_code == 202 and not response.content:
                return None  # Aceptación asíncrona. Aún hace falta leer y verificar la entrada.
            raise RemoteFailure("ThingSpeak devolvió una respuesta que no es JSON") from None

    def feeds(self, first, last):
        params = {"start": utc_iso(first).replace("T", " ")[:19],
                  "end": utc_iso(last).replace("T", " ")[:19],
                  "results": READ_LIMIT, "status": "true", "timezone": "UTC"}
        if self.read_key:
            params["api_key"] = self.read_key
        body = self.request("GET", "/feeds.json", params=params)
        if (not isinstance(body, dict) or not isinstance(body.get("feeds"), list)
                or not isinstance(body.get("channel"), dict)
                or body["channel"].get("id") != self.channel):
            raise RemoteFailure("ThingSpeak devolvió una lectura de canal inválida")
        feeds = body["feeds"]
        if len(feeds) >= READ_LIMIT:
            if first == last:
                raise RemoteFailure("No es posible verificar el intervalo del canal")
            middle = (first + last) // 2
            return self.feeds(first, middle) + self.feeds(middle + 1, last)
        return feeds

    def send(self, updates):
        body = self.request("POST", "/bulk_update.json",
                            json={"write_api_key": self.write_key, "updates": updates})
        if body is not None and (not isinstance(body, dict) or body.get("success") is not True):
            raise RemoteFailure("ThingSpeak rechazó el lote (0 o success distinto de true)")
        LOG.info("Lote aceptado (%d tramas), pendiente de cotejo remoto", len(updates))


def same_values(update, feed):
    for i in range(1, len(FIELDS) + 1):
        key = f"field{i}"
        wanted, actual = update.get(key), feed.get(key)
        if wanted is None:
            if actual not in (None, ""):
                return False
        elif actual is None:
            return False
        else:
            try:
                if Decimal(str(wanted)) != Decimal(str(actual)):
                    return False
            except InvalidOperation:
                return False
    return True


def index_feeds(feeds):
    available = {}
    for feed in feeds:
        try:
            received_at = datetime.fromisoformat(feed["created_at"].replace("Z", "+00:00"))
            if received_at.utcoffset() is None:
                raise ValueError
            epoch = int(received_at.timestamp())
            entry_id = feed["entry_id"]
            if type(entry_id) is not int or entry_id <= 0:
                raise ValueError
        except (KeyError, TypeError, ValueError, AttributeError, OverflowError):
            raise RemoteFailure("El canal devolvió una entrada sin hora o entry_id verificable") from None
        if epoch in available:
            raise RemoteFailure("El canal devolvió más de una entrada en el mismo segundo")
        available[epoch] = feed
    return available


def cycle(con, remote, device):
    rows = pending(con, remote.channel, device)
    if not rows:
        return
    first, last = rows[0]["ts_origen"], rows[-1]["ts_origen"]
    available = index_feeds(remote.feeds(first - 1, last + 1))

    decisions = []
    updates = {}
    for row in rows:
        epoch = row["ts_origen"]
        update = make_update(row)
        existing = available.get(epoch)
        if existing is None:
            # ThingSpeak admite un registro por timestamp. Enviar primero la menor seq.
            updates.setdefault(epoch, update)
            continue
        if existing.get("status") != update["status"] or not same_values(update, existing):
            LOG.warning("Conflicto con ThingSpeak en hora %s, seq=%s", update["created_at"], row["seq"])
            decisions.append((remote.channel, row["id"], "conflicto", None))
            continue
        decisions.append((remote.channel, row["id"], "confirmado", existing["entry_id"]))
    if decisions:
        with con:
            con.executemany(
                """INSERT INTO thingspeak_entregas(canal, telemetria_id, estado, entry_id)
                   VALUES (?, ?, ?, ?) ON CONFLICT(canal, telemetria_id) DO NOTHING""", decisions)
        LOG.info("Confirmadas por lectura: %d. Conflictos: %d",
                 sum(item[2] == "confirmado" for item in decisions),
                 sum(item[2] == "conflicto" for item in decisions))
    if updates:
        remote.send(list(updates.values()))


def main():
    import fcntl

    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    key = os.getenv("THINGSPEAK_WRITE_KEY")
    channel = os.getenv("THINGSPEAK_CHANNEL_ID", "")
    if not key or not channel.isdecimal() or int(channel) <= 0:
        raise SystemExit("Configura THINGSPEAK_CHANNEL_ID y THINGSPEAK_WRITE_KEY.")
    with DB.with_suffix(DB.suffix + ".thingspeak.lock").open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise SystemExit("Ya existe un publicador para esta base.") from None
        with requests.Session() as session:
            remote = ThingSpeak(session, int(channel), key, os.getenv("THINGSPEAK_READ_KEY"))
            delay = INTERVAL_S
            time.sleep(INTERVAL_S)  # También respeta el intervalo tras un reinicio.
            while True:
                try:
                    with closing(sqlite3.connect(DB.as_uri() + "?mode=rw", uri=True, timeout=3)) as con:
                        con.row_factory = sqlite3.Row
                        con.execute("PRAGMA synchronous=FULL")
                        con.execute("PRAGMA foreign_keys=ON")
                        cycle(con, remote, DEVICE)
                    delay = INTERVAL_S
                except RemoteFailure as exc:
                    delay = max(min(300, delay * 2), exc.wait)
                    LOG.warning("%s. Reintento en %d s", exc, delay)
                except sqlite3.Error as exc:
                    delay = min(300, delay * 2)
                    LOG.warning("SQLite temporalmente no disponible (%s). Reintento en %d s", exc, delay)
                time.sleep(delay)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
