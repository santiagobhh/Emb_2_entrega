# Plan de Pruebas en Hardware — Tostadora IoT (ESP32 + MicroSD + DS3231 + MQTT)

Este documento describe los 5 ensayos obligatorios para validar integridad de datos, política de tiempo UTC, *store-and-forward*, manejo de fallos de microSD y recuperación tras cortes de energía.

**Requisitos previos:**
- Raspberry Pi con Mosquitto en ejecución y base de datos SQLite activa, en la misma subred que el ESP32 (`MQTT_BROKER_URL` y `NTP_SERVER_LOCAL` configurados en `mqtt_credentials.h`).
- Monitor serial conectado (`idf.py monitor`) para observar los logs `[TIME_SVC]`, `[DATA_STORE]`, `[MQTT_MGR]`, `[PIPELINE]`, `[STACK_WM]` y `[SD_STATS]`.
- Suscripción de observación en la Raspberry Pi:
  ```bash
  mosquitto_sub -h localhost -t "tostadora/#" -v
  ```

---

## Prueba 1 — Corte de energía sin red y verificación del RTC DS3231

**Objetivo:** Verificar que el DS3231 guarda hora UTC válida, el flag OSF permanece en 0 con batería CR2032, y al arrancar sin WiFi la hora del sistema coincide con el reloj de referencia.

1. Arranca el ESP32 con WiFi disponible para que SNTP sincronice al menos una vez.
2. Verifica en el monitor serial la línea:
   `TIME_SVC: SNTP sincronizado: ajuste del RTC = N s (UTC=...)`
3. Apaga el router o desconecta el ESP32 de la red WiFi (o apaga el AP temporalmente) y **corta completamente la alimentación del ESP32** durante al menos 60 segundos.
4. Vuelve a energizar el ESP32 **sin conexión WiFi**.
5. Verifica en el monitor serial:
   - Aparece `Reloj del sistema inicializado desde DS3231 UTC: YYYY-MM-DD HH:MM:SSZ` y NO aparece advertencia de `OSF=1`.
   - En las tramas guardadas en `/sdcard/outbox/outbox_NNNNNN.jsonl` (y en el OLED en hora local `UTC-5`), `"ts_fuente"` es `"rtc"`.
6. Compara el valor `"ts"` (convertido con `date -u -d @<ts>`) con la hora UTC real (`date -u`): la diferencia debe ser ≤ 2 segundos.
7. *(Prueba negativa OSF)* Si retiras la pila CR2032 del DS3231 unos segundos y la reinsertas sin red, verifica que al arrancar el log indique `RTC DS3231 no confiable al arrancar (OSF=1...)` y las tramas emitan `"ts":0,"ts_fuente":"none"` hasta que vuelva SNTP.

---

## Prueba 2 — Pérdida de AP/Broker, eventos y Last Will (LWT)

**Objetivo:** Verificar detección de desconexión, emisión del Last Will retenido y backoff exponencial con jitter sin bloquear `wifi_event_handler`.

1. Con ESP32 conectado a la Raspberry Pi, verifica en `mosquitto_sub`:
   `tostadora/tostadora-01/estado online`
2. Detén Mosquitto en la Raspberry Pi (`sudo systemctl stop mosquitto`) o apaga el punto de acceso WiFi.
3. Observa en `mosquitto_sub` (si solo apagaste el AP / desconectaste el cable del ESP32 esperando el keepalive de 30 s, ~45 s máx):
   `tostadora/tostadora-01/estado offline` (publicado por el broker vía LWT con `retain=1`).
4. Observa en el monitor serial del ESP32:
   - Se registra `MQTT_EVENT_DISCONNECTED recibido` o `WiFi STA desconectado`.
   - Los intentos de reconexión muestran backoff creciente (`~1 s`, `~2 s`, `~4 s`, `~8 s`, `~16 s`, `~32 s`, `~60 s` con ±20 % jitter), y nunca se llama `esp_mqtt_client_publish` sin conexión.
   - Si el broker vuelve tras encender Mosquitto (`sudo systemctl start mosquitto`), la primera publicación en `tostadora/tostadora-01/estado` vuelve a `online` y el backoff se reinicia a `1 s`.
5. Durante el corte de red, presiona un botón físico o cambia modo y verifica que la FSM responde instantáneamente a 20 ms sin retrasos y el evento se encola localmente.

---

## Prueba 3 — 5 minutos sin red (integridad SD vs SQLite sin huecos de `seq`)

**Objetivo:** Confirmar que no se pierde ni duplica ninguna muestra durante 5 minutos offline y que el reenvío respeta la tasa límite (≤ 10 msg/s) sin degradar sensores.

1. Anota el último `seq` recibido en SQLite (`SELECT MAX(seq) FROM telemetria;`).
2. Desconecta el broker Mosquitto o el WiFi durante **5 minutos exactos** (~150 tramas de telemetría cada 2 s + cualquier cambio de estado manual).
3. Durante esos 5 minutos verifica en consola serial:
   - `[PIPELINE]` no reporta desviaciones > 20 % del periodo de 2000 ms.
   - `[SD_STATS]` incrementa `seq` cada 2 s, `ack` se mantiene fijo en el último valor previo al corte, `prom` y `max` de escritura en SD son razonables (típicamente pocos milisegundos).
4. Restaura Mosquitto / WiFi.
5. Observa en la consola del ESP32 y en la Raspberry Pi:
   - Las ~150 tramas pendientes se reenvían ordenadas por `seq` a una tasa ≤ 10 msg/s (`ack_seq` avanza de forma contigua al recibir `PUBACK`).
   - Al vaciarse la cola, la latencia `muestra->PUBACK` en tiempo real vuelve a unos pocos cientos de milisegundos.
6. Comprueba en SQLite que:
   - El número de filas nuevas entre `seq_inicio` y `seq_fin` coincide exactamente con las líneas añadidas en `/sdcard/outbox/outbox_*.jsonl`.
   - No existen huecos: `SELECT COUNT(*), MIN(seq), MAX(seq), (MAX(seq) - MIN(seq) + 1) FROM telemetria WHERE seq > <seq_inicio>;` cumple `COUNT(*) == MAX - MIN + 1` (sumando también la tabla `eventos` pues comparten secuencia única).

---

## Prueba 4 — Retiro y reinserción de MicroSD en operación

**Objetivo:** Verificar que retirar la SD en caliente no bloquea la FSM ni la seguridad, activa el anillo RAM de 64 entradas, emite `sd_error` y reanuda el guardado al reinsertar.

1. Con el sistema encendido y funcionando normalmente, **retira físicamente la tarjeta MicroSD**.
2. Observa en los siguientes 2–4 segundos:
   - `sdcard_logger_mark_unmounted()` limpia `EVT_SD_OK` y el icono `[SD]` desaparece en OLED/logs.
   - Se genera y encola el evento `{"evento":"sd_error","estado":"SD_ERROR",...}` (visible en `tostadora/<id>/evento` si hay MQTT).
   - Las tramas nuevas se retienen en el anillo RAM (`RAM=1, 2, 3...` en `[SD_STATS]`). Si pasa de 64 sin SD y sin ACK, `desc` contabiliza los descartados más antiguos.
   - El sistema **NO se reinicia** y `store_writer` reintenta montar cada 10 s.
3. Tras 30–60 segundos, **reinserta la tarjeta MicroSD**.
4. En máximo 10 segundos:
   - Aparece `TARJETA MICROSD REMONTADA EXITOSAMENTE EN /sdcard`.
   - Aparece `Volcando N mensajes del anillo RAM hacia MicroSD...`.
   - `RAM` vuelve a `0` en `[SD_STATS]` y el icono `[SD]` reaparece.
5. Verifica que las muestras generadas mientras no había SD quedaron volcadas en `/sdcard/outbox/outbox_NNNNNN.jsonl` en orden estricto de `seq`.

---

## Prueba 5 — Corte de energía en marcha (no pérdida ni duplicación de `seq`)

**Objetivo:** Confirmar persistencia de `seq_hint` y `ack_seq` en NVS y recuperación al arranque sin repetir `seq` ni perder pendientes confirmados en disco.

1. Deja el sistema corriendo al menos 30 segundos (para garantizar al menos un `fsync` cada 5 s / 10 líneas y persistencia en NVS).
2. Desconecta el broker (`mosquitto` detenido) durante 20 segundos para que se acumulen ~10 líneas **ya sincronizadas en SD** (`fsync`) con `seq > ack_seq`.
3. Corta abruptamente la alimentación del ESP32 **sin apagar limpiamente**.
4. Enciende el broker Mosquitto de nuevo y energiza el ESP32.
5. Observa en el arranque:
   - `[DATA_STORE]` imprime `seq_hint=..., max_sd_seq=... -> próximo seq=..., ack_seq=...`.
   - El primer `seq` generado tras el reinicio es estrictamente mayor que `max(max_sd_seq, seq_hint)` (nunca repite ningún `seq` previo, aunque haya un salto por el último bloque no sincronizado o por el paso de `seq_hint`).
   - Todas las líneas con `seq > ack_seq` almacenadas antes del corte se reenvían a la Raspberry Pi al conectar MQTT, y cualquier mensaje que ya hubiera llegado antes del corte sin guardar `ack_seq` en NVS es deduplicado limpiamente en SQLite por `(device_id, seq)`.

