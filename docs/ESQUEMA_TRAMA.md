# Esquema de Trama MQTT — Tostadora de Café IoT (Versión 1)

Este es el contrato histórico. Para tramas nuevas y la migración del consumidor, consulta [CONTRATO_MQTT_V2.md](CONTRATO_MQTT_V2.md).

Contrato compartido entre el firmware ESP32 y la Raspberry Pi (Mosquitto + SQLite + Flask).
Todos los tópicos usan la jerarquía `tostadora/<id>/<tipo>` donde `<id>` corresponde a la macro `DEVICE_ID` configurada en `mqtt_credentials.h` (por defecto `"tostadora-01"`).

---

## 1. Tópicos, QoS, Retain y Frecuencia

| Tópico | Dirección | QoS | Retain | Frecuencia / Disparador |
|---|---|---|---|---|
| `tostadora/<id>/telemetria` | ESP32 → Broker | 1 | 0 | Cada **2 s** (vía *store-and-forward* en SD) |
| `tostadora/<id>/evento` | ESP32 → Broker | 1 | 0 | Por cambio de estado FSM, falla TC, emergencia o error SD |
| `tostadora/<id>/estado` | ESP32 → Broker | 1 | 1 | `"online"` al conectar / `"offline"` por Last Will (LWT) |
| `tostadora/<id>/comando` | Broker → ESP32 | 1 | — | Bajo demanda desde operador / dashboard |

> **Justificación de QoS 1:** el esquema *store-and-forward* en microSD requiere confirmación `PUBACK` (`MQTT_EVENT_PUBLISHED`) para avanzar de forma contigua el puntero persistente `ack_seq` sin perder muestras durante desconexiones o cortes de energía. La Raspberry Pi deduplica por `(device_id, seq)`.

---

## 2. Trama de Telemetría (`tostadora/<id>/telemetria`)

JSON compacto (< 512 bytes):

```json
{
  "ver": 1,
  "device_id": "tostadora-01",
  "seq": 128,
  "ts": 1764615600,
  "ts_fuente": "sntp",
  "temp_c": 182.5,
  "tc_ok": true,
  "peso_g": 250.0,
  "estado": "ROASTING",
  "modo": 0,
  "pwm_ptc": 100,
  "pwm_blw": 47,
  "pwm_mtr": 100,
  "volt_v": 10.00,
  "corr_a": 1.250,
  "pot_w": 12.5,
  "t_trans_s": 120,
  "t_cfg_s": 540
}
```

### Diccionario de campos

| Campo | Tipo | Rango / Valores válidos | Descripción |
|---|---|---|---|
| `ver` | `int` | `1` | Versión del contrato de trama |
| `device_id` | `string` | `DEVICE_ID` | Identificador único de la tostadora |
| `seq` | `uint32` | `>= 1` | Secuencia monotónica compartida (telemetría + eventos), persistente en NVS + SD |
| `ts` | `int64` | Epoch UTC (s) o `0` | Tomado en el instante de la muestra desde el reloj del sistema |
| `ts_fuente` | `string` | `"sntp"`, `"rtc"`, `"none"` | Fuente de la marca de tiempo (`ts = 0` si `"none"`) |
| `temp_c` | `float` | °C (`%.1f`) | Temperatura de la termocupla MAX6675 |
| `tc_ok` | `bool` | `true` / `false` | Estado de conexión de la termocupla |
| `peso_g` | `float` | g (`%.1f`) | Peso medido por la celda HX711 |
| `estado` | `string` | `STANDBY`, `PREHEATING`, `CHARGING`, `ROASTING`, `PAUSED`, `COOLDOWN`, `EMERGENCY` | Estado actual de la FSM |
| `modo` | `int` | `0..3` | `0`=Bajo, `1`=Medio, `2`=Alto, `3`=Manual |
| `pwm_ptc` | `int` | `0..100` | Potencia porcentual del calefactor PTC |
| `pwm_blw` | `int` | `0..100` | Velocidad porcentual del blower |
| `pwm_mtr` | `int` | `0..100` | Velocidad porcentual del motor del tambor |
| `volt_v` | `float` | V (`%.2f`) | Tensión medida por INA226 |
| `corr_a` | `float` | A (`%.3f`) | Corriente medida por INA226 |
| `pot_w` | `float` | W (`%.1f`) | Potencia eléctrica medida por INA226 |
| `t_trans_s` | `int` | Segundos (`>= 0`) | Tiempo transcurrido de la fase actual |
| `t_cfg_s` | `int` | Segundos (`>= 0`) | Tiempo total configurado del perfil |

---

## 3. Trama de Eventos (`tostadora/<id>/evento`)

JSON emitido una sola vez por transición o incidente, almacenado con el mismo contador `seq` en el *outbox* JSON Lines:

```json
{
  "ver": 1,
  "device_id": "tostadora-01",
  "seq": 129,
  "ts": 1764615602,
  "ts_fuente": "sntp",
  "evento": "inicio_tostion",
  "estado": "ROASTING",
  "temp_c": 182.5
}
```

### Valores de `evento` y `estado`

| `evento` | `estado` asociado | Disparador |
|---|---|---|
| `standby` | `STANDBY` | Paso a reposo |
| `precalentamiento` | `PREHEATING` | Inicio de precalentamiento |
| `carga_grano` | `CHARGING` | Cámara precalentada lista para cargar grano |
| `inicio_tostion` | `ROASTING` | Inicio o reanudación de tostión |
| `pausa` | `PAUSED` | Pausa solicitada por botón o comando MQTT |
| `enfriamiento` | `COOLDOWN` | Fin de perfil o detención hacia enfriamiento |
| `emergencia` | `EMERGENCY` | Sobretemperatura sostenida (`>= EMERGENCY_TEMP_CUTOFF_C`) |
| `falla_termocupla` | `TC_ERROR` | Termocupla pasa de conectada a desconectada |
| `sd_error` | `SD_ERROR` | Fallo de montaje/E-S en SD o tarjeta llena con pendientes |

---

## 4. Comandos (`tostadora/<id>/comando`)

Payloads aceptados en texto plano (QoS 1):

- `START` — Inicia tostión directa (`ROASTER_CMD_START_ROAST`)
- `PREHEAT` — Inicia precalentamiento (`ROASTER_CMD_START_PREHEAT`)
- `STOP` — Detiene y pasa a enfriamiento o restablece desde enfriamiento/emergencia (`ROASTER_CMD_STOP`)
- `PAUSE` — Pausa o reanuda (`ROASTER_CMD_PAUSE_RESUME`)
- `TARE` — Ejecuta tara del HX711 (`ROASTER_CMD_TARE`)
- `MODE` — Avanza cíclicamente entre modos 1 → 2 → 3 (`ROASTER_CMD_CYCLE_MODE`)
- `MODE_0`, `MODE_1`, `MODE_2`, `MODE_3` — Selecciona un modo específico (`ROASTER_CMD_SET_MODE`)

Cualquier otro payload es rechazado y registrado en el log sin alterar la seguridad térmica.

---

## 5. Política de Tiempo (UTC vs Hora Local)

- El reloj interno del ESP32 y el DS3231 operan y persisten **exclusivamente en UTC** (epoch en segundos).
- Todas las tramas JSON (`telemetria`, `evento`) y las rotaciones diarias de `/sdcard/outbox/outbox_NNNNNN.jsonl` usan **UTC**.
- La pantalla OLED SSD1306, la consola UART y el CSV heredado (`/sdcard/tostion.csv`) aplican únicamente al formatear en pantalla el desfase constante `TZ_OFFSET_SEC = -18000` (UTC-5 Colombia), sin modificar jamás los registros del DS3231.

