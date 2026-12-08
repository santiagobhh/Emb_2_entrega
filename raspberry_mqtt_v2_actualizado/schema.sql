-- Esquema SQLite de la Tostadora IoT (versión 1 de la trama)
-- WAL: lecturas del dashboard sin bloquear las escrituras del receptor.
PRAGMA journal_mode = WAL;

CREATE TABLE IF NOT EXISTS telemetria (
    ver INTEGER NOT NULL DEFAULT 1 CHECK(ver IN (1,2)),
    payload_json TEXT,
    paso INTEGER,
    temp_obj_c REAL,
    temp_precal_c REAL,
    t_rest_s INTEGER,
    t_enfr_s INTEGER,
    pot_est_w REAL,
    energia_est_wh REAL,
    ptc_activo INTEGER,
    emergencia INTEGER,
    alarmas INTEGER,
    pwm_raw TEXT,
    hx_ok INTEGER,
    ina_ok INTEGER,
    rtc_ok INTEGER,
    rtc_osf INTEGER,
    temp_rtc_c REAL,
humedad_pct REAL,
presion_hpa REAL,
temp_amb_c REAL,
    oled_ok INTEGER,
    wifi_ok INTEGER,
    wifi_ip TEXT,
    mqtt_ok INTEGER,
    sd_ok INTEGER,
    perfiles TEXT,
    sd TEXT,
    puback TEXT,
    pila_b TEXT,

    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    device_id     TEXT    NOT NULL,
    seq           INTEGER NOT NULL CHECK (seq >= 0),
    ts_origen     INTEGER NOT NULL CHECK (ts_origen >= 0),   -- epoch UTC (instante de la muestra)
    ts_fuente     TEXT    NOT NULL CHECK (ts_fuente IN ('rtc','sntp','none')),
    ts_recepcion  INTEGER NOT NULL,                          -- epoch UTC (reloj de la Raspberry)
    temp_c        REAL,
    tc_ok         INTEGER NOT NULL CHECK (tc_ok IN (0,1)),
    peso_g        REAL,
    estado        TEXT    NOT NULL,
    modo          INTEGER NOT NULL CHECK (modo BETWEEN 0 AND 3),
    pwm_ptc       INTEGER NOT NULL CHECK (pwm_ptc BETWEEN 0 AND 100),
    pwm_blw       INTEGER NOT NULL CHECK (pwm_blw BETWEEN 0 AND 100),
    pwm_mtr       INTEGER NOT NULL CHECK (pwm_mtr BETWEEN 0 AND 100),
    volt_v        REAL,
    corr_a        REAL,
    pot_w         REAL,
    t_trans_s     INTEGER NOT NULL,
    t_cfg_s       INTEGER NOT NULL,
    UNIQUE (device_id, seq)                                  -- idempotencia ante duplicados QoS 1
);
CREATE INDEX IF NOT EXISTS idx_telem_dev_ts ON telemetria (device_id, ts_origen);

CREATE TABLE IF NOT EXISTS eventos (
    ver INTEGER NOT NULL DEFAULT 1 CHECK(ver IN (1,2)),
    payload_json TEXT,
    tc_ok INTEGER CHECK(tc_ok IN (0,1)),
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    device_id     TEXT    NOT NULL,
    seq           INTEGER NOT NULL CHECK (seq >= 0),
    ts_origen     INTEGER NOT NULL CHECK (ts_origen >= 0),
    ts_fuente     TEXT    NOT NULL CHECK (ts_fuente IN ('rtc','sntp','none')),
    ts_recepcion  INTEGER NOT NULL,
    evento        TEXT    NOT NULL,
    estado        TEXT    NOT NULL,
    temp_c        REAL,
    UNIQUE (device_id, seq)
);
CREATE INDEX IF NOT EXISTS idx_evt_dev_ts ON eventos (device_id, ts_origen);

-- Estado de cada nodo: online/offline (Last Will) y última vez visto
CREATE TABLE IF NOT EXISTS nodos (
    device_id     TEXT PRIMARY KEY,
    estado        TEXT NOT NULL DEFAULT 'desconocido',
    ts_estado     INTEGER,
    last_seen     INTEGER,
    last_seq      INTEGER
);

-- Tramas que no pasaron la validación (se guardan para depurar y se descartan)
CREATE TABLE IF NOT EXISTS invalidos (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    ts_recepcion  INTEGER NOT NULL,
    topic         TEXT,
    payload       TEXT,
    motivo        TEXT
);

CREATE INDEX IF NOT EXISTS idx_telem_dev_ts_seq ON telemetria(device_id,ts_origen,seq);
CREATE INDEX IF NOT EXISTS idx_telem_dev_id ON telemetria(device_id,id);

CREATE TABLE IF NOT EXISTS thingspeak_entregas (
    canal INTEGER NOT NULL,
    telemetria_id INTEGER NOT NULL REFERENCES telemetria(id),
    estado TEXT NOT NULL CHECK (estado IN ('confirmado', 'conflicto')),
    entry_id INTEGER CHECK (entry_id > 0),
    CHECK ((estado = 'confirmado') = (entry_id IS NOT NULL)),
    PRIMARY KEY (canal, telemetria_id)
);
CREATE UNIQUE INDEX IF NOT EXISTS idx_thingspeak_entrada
    ON thingspeak_entregas(canal,entry_id) WHERE entry_id IS NOT NULL;
