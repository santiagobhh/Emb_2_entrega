# Contrato MQTT v2 de la Tostadora

El ESP32 publica la telemetría cada 2 s en el tópico existente. Las tramas nuevas de telemetría y de eventos llevan `ver: 2`. El consumidor debe admitir también `ver: 1` para recuperar mensajes previos almacenados en la microSD.

## Inventario de hardware y variables

| Componente | Conexión y adquisición en el firmware | Variables y rango |
|---|---|---|
| Termocupla tipo K y MAX6675 | SPI3 dedicado, SCK GPIO 17, SO GPIO 35, CS GPIO 15. SPI a 1 MHz. Se lee una trama de 16 bits cada 300–400 ms. | Temperatura de cámara en °C, resolución de 0,25 °C, rango del chip 0…1023,75 °C. El bit D2 informa circuito abierto. D15/D1 y el resultado SPI permiten detectar algunas tramas anómalas. En MQTT una muestra de 0,00 °C se considera ambigua por los casos observados de lectura con todos los bits bajos. |
| BME280 | Bus dedicado I²C1, dirección `0x76` o `0x77`, SDA GPIO 16, SCL GPIO 33 y alimentación de 3,3 V. Al arrancar se verifica el ID `0x60`. La telemetría lee los tres canales juntos cada 2 s. | Temperatura ambiente en °C, presión en hPa y humedad relativa en %. |
| RTC DS3231 | I²C `0x68` en el mismo bus. En la configuración normal, el DS3231 ajusta el reloj del ESP32 al arrancar y cada diez minutos. SNTP solo se activa con `CONFIG_TOSTADORA_SNTP` para ensayos. | Fecha/hora UTC del RTC, validada por el firmware entre 2024 y 2099. El diagnóstico lee comunicación, `OSF` y temperatura interna del encapsulado cada ≈10 s desde `data_pipeline`. La temperatura tiene pasos de 0,25 °C y se publica entre −40 y 85 °C. |
| Tres pulsadores digitales | Inicio/paro en GPIO 13 con pull-up interno. Pausa/reanudación en GPIO 39 (VN) y cambio de modo en GPIO 36 (VP), ambos con pull-up externo de 10 kΩ a 3,3 V. Cada pulsador cierra a GND y la tarea los sondea cada ≈20 ms. | Los cambios se observan en la FSM. El firmware no conserva en telemetría el nivel de cada pulsador ni el origen de cada comando. |
| MicroSD | SPI2 con GPIO 18/19/23 y CS GPIO 5, reloj máximo de 1 MHz, FATFS en `/sdcard`. | Montaje, disponibilidad de la cola persistente, espacio estimado, latencias, confirmaciones, remontajes y descartes. El outbox CSV registra telemetría y eventos en todas las fases. El CSV de tostión es un registro separado. |
| Pantalla SSD1306 | I²C `0x3C` o `0x3D`, sondeo al arranque. | Indicador de inicialización `oled_ok`. |

El RTC y el ESP32 comparten la referencia UTC mediante `time_service`. `temp_rtc_c` es la temperatura interna del DS3231, `temp_c` es la temperatura de cámara y `temp_amb_c` es la temperatura en el BME280. Las cadenas `C1:CERR` y `C2:CERR` en el monitor serie son texto fijo. No hay GPIO, sensor ni controlador de posición de compuertas en el firmware activo, por lo que el contrato v2 omite esos estados.

| Actuador o variable | Implementación observada |
|---|---|
| Calefactor PTC | LEDC a 1 kHz, GPIO 4. Se transmite el duty que registra el driver y su estado activo derivado. |
| Soplador centrífugo BG0903 | LEDC a 1 kHz, GPIO 25, etapa MOSFET. Se transmite duty. |
| Motorreductor de tambor | Puente H BTS7960, PWM GPIO 26/27 y habilitación GPIO 14/32. PWM a 1 kHz, el driver usa el canal izquierdo para giro antihorario cuando hay mando. Se transmite duty. |
| Perfiles por defecto | Bajo 198 °C/540 s, Medio 208 °C/660 s, Alto 218 °C/780 s y Manual 200 °C/720 s. Los PWM configurados se incluyen en la tabla `perfiles`. |
| Potencia y energía estimadas | La FSM suma las contribuciones de PTC y soplador por duty y añade 8 W cuando acciona el motor. Integra a pasos nominales de 1 s desde el arranque. |
| Supervisión | Estado y paso de FSM, tiempo transcurrido, objetivo, tiempo restante calculado, alarma observable de temperatura, enclavamiento observable del soplador y estado de emergencia. No hay realimentación de RPM ni de movimiento del motor. |

## Tópicos, entrega y frecuencia

| Tópico | Dirección | Carga útil | QoS | Retain | Frecuencia |
|---|---|---|---|---|---|
| `tostadora/tostadora-01/telemetria` | ESP32 → broker | JSON v1 o v2 | 1 | 0 | Se genera cada 2 s con `vTaskDelayUntil`. El vaciado del outbox puede llegar en ráfagas. |
| `tostadora/tostadora-01/evento` | ESP32 → broker | JSON v1 o v2 | 1 | 0 | Por transición de fase o incidente detectado por el pipeline. |
| `tostadora/tostadora-01/estado` | ESP32 → broker | Texto `online` o `offline` | 1 | 1 | `online` al conectar, `offline` mediante Last Will. |
| `tostadora/tostadora-01/comando` | Raspberry → broker → ESP32 | Texto `START`, `PREHEAT`, `STOP`, `PAUSE`, `MODE` o `MODE_0`…`MODE_3` | 1 | 0 | A demanda. Publicar sin retención. El comando histórico `TARE` se ignora. |

Se conserva MQTT autenticado y la reconexión automática con retroceso exponencial y jitter. Telemetría y eventos comparten `seq`. El contador se restaura de NVS y del máximo leído del outbox. El ESP32 reenvía los pendientes a partir de la posición confirmada, usa una ventana de hasta ocho mensajes, limita las ráfagas a diez mensajes/s y persiste el avance confirmado por PUBACK. PUBACK significa recepción por el broker. La escritura en SQLite ocurre de forma independiente en la Raspberry.

## Campos comunes a telemetría y eventos

Todos los campos de las tablas son **obligatorios en v2**. `null` indica ausencia de un valor en un campo presente. Las columnas nuevas son opcionales al convertir históricos v1. `INTEGER` representa también los booleanos SQLite, como `0` o `1`. Los tiempos epoch se almacenan con enteros de 64 bits.

| Campo JSON | Tipo JSON | Unidad, rango y significado | SQLite |
|---|---|---|---|
| `ver` | entero | `2` para tramas nuevas, `1` para históricas | `INTEGER` |
| `device_id` | cadena | Identificador del emisor. Para esta instalación, `tostadora-01`. | `TEXT` |
| `seq` | entero | `1…4294967295`, secuencia compartida por telemetría y eventos | `INTEGER` |
| `ts` | entero | Segundos epoch UTC. `0` si aún no hay hora válida, en otro caso `≥1704067200`. | `INTEGER` |
| `ts_fuente` | cadena | `rtc`, `sntp` o `none`. `none` corresponde a `ts=0`. | `TEXT` |
| `temp_c` | número o `null` | °C, `0,25…1023,75` en incrementos de 0,25. | `REAL` nullable |
| `tc_ok` | booleano | `true` si la adquisición MAX6675 es reciente y `temp_c` es publicable. En v2, `false` incluye el cero crudo ambiguo. | `INTEGER` |
| `estado` | cadena | `STANDBY`, `PREHEATING`, `CHARGING`, `ROASTING`, `PAUSED`, `COOLDOWN` o `EMERGENCY`. En eventos se aceptan además `TC_ERROR` y `SD_ERROR`. | `TEXT` |

## Campos adicionales de telemetría

| Campo JSON | Tipo JSON | Unidad, rango y significado | SQLite |
|---|---|---|---|
| `peso_g` | número o `null` | g netos en registros históricos. El firmware actual publica `null`. | `REAL` nullable |
| `modo` | entero | `0` Bajo, `1` Medio, `2` Alto, `3` Manual | `INTEGER` |
| `pwm_ptc` | entero | `0…100` %, duty PTC truncado a partir de 0–255 | `INTEGER` |
| `pwm_blw` | entero | `0…100` %, duty soplador | `INTEGER` |
| `pwm_mtr` | entero | `0…100` %, duty motor | `INTEGER` |
| `volt_v` | número o `null` | V, tensión de bus histórica `0…36`. El firmware actual envía `null`. | `REAL` nullable |
| `corr_a` | número o `null` | A, corriente histórica `0…8,192`. El firmware actual envía `null`. | `REAL` nullable |
| `pot_w` | número o `null` | W, potencia eléctrica histórica `0…294,9`. El firmware actual envía `null`. | `REAL` nullable |
| `t_trans_s` | entero | s, `≥0`, cronómetro de la FSM. Avanza en precalentamiento y tostión. Queda congelado en carga, pausa y enfriamiento, y vuelve a cero al iniciar la tostión o al terminar el enfriamiento. | `INTEGER` |
| `t_cfg_s` | entero | s, `30…3600`, duración del perfil. En precalentamiento, carga y sus pausas, los 600 s son una referencia de interfaz. | `INTEGER` |
| `paso` | entero | `0` reposo, `1` precalentamiento/carga, `2` tostión, `3` enfriamiento/emergencia. En pausa conserva el paso de la fase suspendida. | `INTEGER` |
| `temp_obj_c` | número | °C, `80…224`, objetivo del perfil o referencia de precalentamiento en precalentamiento, carga y sus pausas. | `REAL` |
| `temp_precal_c` | número | °C, `80…220`, objetivo de precalentamiento; valor inicial 185 | `REAL` |
| `t_rest_s` | entero | s, `0…3600`, `max(t_cfg_s − t_trans_s, 0)`. No representa el temporizador independiente de enfriamiento. | `INTEGER` |
| `t_enfr_s` | entero o `null` | s, `0…60`, cuenta regresiva de enfriamiento. `null` fuera de `COOLDOWN`. | `INTEGER` nullable |
| `pot_est_w` | número | W, `0…100,62`, máximo teórico del modelo existente de PWM | `REAL` |
| `energia_est_wh` | número | Wh, `≥0`, acumulado estimado desde el arranque. Puede usar notación exponencial JSON. | `REAL` |
| `ptc_activo` | booleano | `true` si el duty PTC reportado por el driver es mayor que cero | `INTEGER` |
| `emergencia` | booleano | `true` si el bit de emergencia está activo o la FSM está en `EMERGENCY` | `INTEGER` |
| `alarmas` | entero | Máscara `0…31`, puede contener varios bits a la vez | `INTEGER` |
| `pwm_raw` | arreglo de tres enteros | `[PTC, soplador, motor]`, cada valor `0…255` cuentas LEDC | `TEXT` JSON o tres `INTEGER` |
| `hx_ok` | booleano | Validez del peso en registros históricos. El firmware actual publica `false`. | `INTEGER` |
| `ina_ok` | booleano | Validez de la lectura eléctrica histórica. El firmware actual envía `false`. | `INTEGER` |
| `rtc_ok` | booleano | DS3231 respondió en la última consulta de diagnóstico. Indica comunicación, no fiabilidad de fecha. | `INTEGER` |
| `rtc_osf` | booleano o `null` | `true` si el DS3231 reporta que el oscilador se detuvo. `null` si no hubo lectura. | `INTEGER` nullable |
| `temp_rtc_c` | número o `null` | °C, `−40…85`, temperatura interna del RTC | `REAL` nullable |
| `temp_amb_c` | número o `null` | °C, `−40…85`, temperatura ambiente en el BME280 | `REAL` nullable |
| `presion_hpa` | número o `null` | hPa, `300…1100`, presión atmosférica local en el BME280 | `REAL` nullable |
| `humedad_pct` | número o `null` | % HR, `0…100`, humedad relativa en el BME280 | `REAL` nullable |
| `oled_ok` | booleano | La pantalla se inicializó correctamente al arrancar. | `INTEGER` |
| `wifi_ok` | booleano | La interfaz Wi‑Fi STA dispone de IPv4. | `INTEGER` |
| `wifi_ip` | cadena o `null` | IPv4 STA, hasta 15 caracteres. `null` sin conexión STA. | `TEXT` nullable |
| `mqtt_ok` | booleano | El bit de conexión al broker estaba activo al capturar la muestra. | `INTEGER` |
| `sd_ok` | booleano | La microSD se reportó montada. Para verificar si la cola tiene espacio, usar `sd.disponible`. | `INTEGER` |
| `perfiles` | arreglo de cuatro arreglos | En orden de `modo`. Cada fila es `[objetivo_c, duracion_s, pwm_ptc_pct, pwm_blw_pct, pwm_mtr_pct]`, con rangos `80…224` °C, `30…3600` s y `0…100` %. | `TEXT` JSON o tabla hija |
| `sd` | objeto o `null` | Diagnóstico de almacenamiento. `null` si no se obtuvo el snapshot sin esperar. | `TEXT` JSON nullable o columnas hijas |
| `puback` | objeto o `null` | Latencias de transmisión. `null` hasta disponer de un PUBACK medido o si no se pudo tomar el snapshot. | `TEXT` JSON nullable o columnas hijas |
| `pila_b` | arreglo de nueve enteros o `null` | Bytes mínimos libres de pila desde el arranque, `0…tamaño asignado de la tarea`, actualizado cada ≈30 s. Orden indicado abajo. | `TEXT` JSON nullable |

`pila_b` sigue este orden fijo: `emerg_task`, `roaster_fsm_task`, `sensor_task`, `button_task`, `ui_datalog_task`, `data_pipeline`, `store_writer`, `mqtt_task`, `time_svc_task`. Vale `null` hasta que se complete la primera medición de las nueve tareas.

| Bit en `alarmas` | Valor | Condición observada |
|---|---:|---|
| 0 | `1` | Lectura de termocupla no publicable. |
| 1 | `2` | Temperatura válida ≥245 °C. Es un indicador instantáneo. El estado de corte se consulta por `emergencia`. |
| 2 | `4` | Reservado. Las tramas históricas lo usaban para indicar peso no publicable. |
| 3 | `8` | PTC con duty mayor que cero y soplador con duty cero. |
| 4 | `16` | microSD sin montar. |

Los siguientes campos hijos son obligatorios cuando el objeto padre es distinto de `null`.

| Campo JSON | Tipo JSON | Unidad y rango | SQLite si se aplana |
|---|---|---|---|
| `sd.disponible` | booleano | Tarjeta montada y cola no marcada como llena | `sd_disponible INTEGER` |
| `sd.llena` | booleano | El gestor detectó falta de espacio para el outbox | `sd_llena INTEGER` |
| `sd.libre_pct` | entero o `null` | `0…100` %, estimación de la última consulta de espacio de la tarjeta actual | `sd_libre_pct INTEGER` |
| `sd.escrituras` | entero | `0…4294967295`, operaciones de escritura/sincronización medidas desde el arranque | `sd_escrituras INTEGER` |
| `sd.prom_us` | entero | `0…4294967295` µs, promedio de esas operaciones. `0` si el contador es `0`. | `sd_prom_us INTEGER` |
| `sd.max_us` | entero | `0…4294967295` µs, máximo observado. `0` si el contador es `0`. | `sd_max_us INTEGER` |
| `sd.ack_seq` | entero | `0…4294967295`, mayor secuencia confirmada observada al capturar. `0` sin confirmaciones observadas. | `sd_ack_seq INTEGER` |
| `sd.ram` | entero | `0…64` mensajes en el anillo de respaldo | `sd_ram INTEGER` |
| `sd.descartes` | entero | `0…4294967295` descartes por cola o anillo llenos desde el arranque | `sd_descartes INTEGER` |
| `sd.remontajes` | entero | `0…4294967295` remontajes exitosos desde el arranque | `sd_remontajes INTEGER` |
| `puback.tx_ms` | entero | `0…4294967295` ms, último envío → PUBACK | `puback_tx_ms INTEGER` |
| `puback.muestra_ms` | entero o `null` | `0…4294967295` ms, encolado → PUBACK. `null` si no se conservaba el tiempo de encolado, como al reenviar históricos. | `puback_muestra_ms INTEGER` |
| `puback.prom_ms` | entero | `0…4294967295` ms, promedio envío → PUBACK desde el arranque | `puback_prom_ms INTEGER` |
| `puback.max_ms` | entero | `0…4294967295` ms, máximo envío → PUBACK desde el arranque | `puback_max_ms INTEGER` |

### Tratamiento de lecturas inválidas

- Una trama MAX6675 con error, circuito abierto, cero ambiguo o sin una actualización válida en 1 s se representa como `tc_ok: false, temp_c: null`. El filtro opera sobre el dato enviado a MQTT y la cola. La señal de entrada usada por el control térmico conserva su comportamiento.
- Se retiró el HX711. Las tramas nuevas llevan `hx_ok: false, peso_g: null` y no activan el bit 2 de `alarmas`. Los históricos conservan su contenido.
- El INA226 fue retirado. Los campos eléctricos heredados conservan sus nombres y se envían como `ina_ok: false, volt_v: null, corr_a: null, pot_w: null`.
- Si el BME280 está ausente al arrancar o si falla la lectura, las tres mediciones ambientales valen `null`. Los consumidores deben admitir que falten los tres campos en tramas v2 anteriores.
- Si el RTC no responde, `rtc_ok` es `false` y `rtc_osf` y `temp_rtc_c` valen `null`. La temperatura interna todavía puede estar disponible con OSF activo. Si el RTC responde pero su hora inicial es inválida, en la configuración normal se puede ajustar por consola USB. Generar la línea con `date '+RTC %s'` en un equipo con la hora correcta, enviarla al monitor serie y pulsar Enter. El firmware vuelve a leer el RTC después de escribir y limpiar OSF. Las tramas previas a la sincronización conservan `ts=0`.
- Si no se obtiene el mutex del snapshot de la FSM dentro de su espera existente, se omite esa muestra sin asignarle `seq`. Los eventos siguen evaluándose y, si se generan sin una lectura térmica válida, llevan `temp_c: null`.

### Ejemplo completo de telemetría v2

```json
{
  "ver": 2,
  "device_id": "tostadora-01",
  "seq": 2780,
  "ts": 1796235677,
  "ts_fuente": "sntp",
  "temp_c": 182.50,
  "tc_ok": true,
  "peso_g": null,
  "estado": "ROASTING",
  "modo": 0,
  "pwm_ptc": 100,
  "pwm_blw": 47,
  "pwm_mtr": 100,
  "volt_v": null,
  "corr_a": null,
  "pot_w": null,
  "t_trans_s": 120,
  "t_cfg_s": 540,
  "paso": 2,
  "temp_obj_c": 198.0,
  "temp_precal_c": 185.0,
  "t_rest_s": 420,
  "t_enfr_s": null,
  "pot_est_w": 92.98,
  "energia_est_wh": 2.18,
  "ptc_activo": true,
  "emergencia": false,
  "alarmas": 0,
  "pwm_raw": [255, 120, 255],
  "hx_ok": false,
  "ina_ok": false,
  "rtc_ok": true,
  "rtc_osf": false,
  "temp_rtc_c": 28.25,
  "temp_amb_c": 24.65,
  "presion_hpa": 1008.20,
  "humedad_pct": 58.40,
  "oled_ok": true,
  "wifi_ok": true,
  "mqtt_ok": true,
  "sd_ok": true,
  "wifi_ip": "192.0.2.10",
  "perfiles": [[198.0, 540, 100, 47, 100], [208.0, 660, 100, 58, 100], [218.0, 780, 100, 70, 100], [200.0, 720, 100, 58, 100]],
  "sd": {"disponible": true, "llena": false, "libre_pct": 85, "escrituras": 142, "prom_us": 15000, "max_us": 45000, "ack_seq": 2779, "ram": 0, "descartes": 0, "remontajes": 0},
  "puback": {"tx_ms": 12, "muestra_ms": 54, "prom_ms": 10, "max_ms": 28},
  "pila_b": [1040, 3092, 2008, 1072, 2716, 3300, 2300, 3400, 1872]
}
```

### Eventos v2

Usan todos los campos comunes y un campo obligatorio adicional `evento` (`string`, SQLite `TEXT`). Los valores posibles son `standby`, `precalentamiento`, `carga_grano`, `inicio_tostion`, `pausa`, `enfriamiento`, `emergencia`, `falla_termocupla` y `sd_error`. Las transiciones de la FSM se capturan cuando ocurren y se entregan por una cola FIFO de ocho entradas a la tarea de telemetría. Si la cola se llena, se informa la pérdida en consola. El evento de termocupla conserva el flanco de pérdida detectado por el driver. El cero ambiguo por sí solo se registra en la muestra periódica. `sd_error` indica un fallo o llenado notificado por el gestor. `inicio_tostion` también se emite al reanudar a `ROASTING`.

```json
{
  "ver": 2,
  "device_id": "tostadora-01",
  "seq": 2781,
  "ts": 1796235679,
  "ts_fuente": "sntp",
  "evento": "falla_termocupla",
  "estado": "TC_ERROR",
  "temp_c": null,
  "tc_ok": false
}
```

## Tamaño, persistencia y sincronización

- **Máximo de ambos payloads MQTT de 1.215 bytes UTF‑8**. `DATA_STORE_MAX_LINE_LEN=1216` incluye el NUL de C. El lector conserva un búfer de 1.218 B para los JSON decodificados y los JSONL históricos. El búfer temporal de CSV tiene 2.865 B para los separadores y el escape de comillas. La salida ESP‑MQTT reserva 1.280 B para payload y cabecera/tópico.
- Los 64 elementos del anillo en RAM y los 16 de la cola crecen 64 B por elemento con el nuevo límite, un total de 5.120 B entre ambos. El cliente ESP‑MQTT también mantiene copias de los paquetes pendientes de confirmación.
- La cola de entrada al escritor conserva profundidad 16 y envío con timeout 0. La lectura del RTC y del BME280 para telemetría ocurre en `data_pipeline` (prioridad 2). Los perfiles se copian con el mutex de la FSM.
- Las tramas nuevas se escriben en `/sdcard/outbox/outbox_NNNNNN.csv`. Cada fila muestra `device_id`, `seq`, `ts` en epoch UTC, `ts_fuente`, estados MQTT y Wi-Fi al capturar, fase, evento, modo y lecturas de temperatura, presión y humedad. `payload_json` guarda la trama MQTT completa con escape CSV. Una celda auxiliar vacía indica que ese campo no aplica o no está disponible. Se puede abrir una copia del CSV en un programa de tablas.
- La rotación es a 256 KiB o al cambio de día UTC. Se leen los JSONL históricos y los CSV en el mismo orden de índices. El checkpoint conserva el índice y el offset físico después de la última fila confirmada. No editar los archivos en la tarjeta que hace de outbox. Una fila incompleta se omite y el escritor abre otro archivo si el más nuevo termina sin salto de línea. La retención solo elimina archivos confirmados según las reglas de antigüedad y espacio. Una imagen previa que solo lea JSONL no puede recuperar los CSV pendientes.
- Se mantiene `fflush` por línea y `fsync` cada 10 líneas o aproximadamente 5 s, además del cierre. Un corte puede perder pendientes en RAM o aún sin sincronizar. Los datos v1 ya persistidos se retransmiten tal como quedaron escritos. No se requiere migrar ni borrar la SD para instalar v2.

## Migración del consumidor Raspberry Pi

1. **`subscriber.py`**. Mantener suscripciones y QoS. Validar el tópico, decodificar UTF‑8 y clasificar por tópico antes de analizar JSON. El tópico `estado` contiene texto. Admitir v1 y v2 en telemetría y eventos. Validar `device_id`, `seq`, `ts` y el tipo de cada campo. Aceptar `null` en las mediciones, `0` como epoch sin sincronizar y campos v2 ausentes en v1. Registrar payload inválido con su tópico y saltarlo sin detener el consumidor. Insertar con parámetros SQL y deduplicar por `(device_id, seq)`, usando una clave única global si ambas clases comparten tabla o sus claves únicas si las almacena por separado. MQTT QoS 1 admite duplicados. Conservar el JSON crudo facilita la auditoría.
2. **`schema.sql`**. Migrar antes de desplegar el consumidor. Añadir `ver INTEGER` y las columnas v2 con los tipos de las tablas anteriores. Las columnas agregadas deben admitir `NULL` para filas v1. Verificar cómo está creado `temp_c`, `peso_g`, `volt_v`, `corr_a` y `pot_w`. Si tienen `NOT NULL`, migrar creando una tabla nueva y copiando las filas en una transacción. Para eventos históricos, `tc_ok` es nullable. Conservar índices, claves y datos existentes. Añadir un índice `(device_id, ts, seq)` a la tabla de muestras si las consultas filtran por fecha.
3. **`app.py`**. Exponer un contrato de API que admita los campos nuevos y `null`. Mostrar potencia medida y estimada con etiquetas separadas. Mostrar el peso y las mediciones eléctricas como «sin dato» si son `null`. Representar `ts=0` como «hora sin sincronizar» y mantener estados y alarmas como información diagnóstica.
4. **`consultas.py`**. Seleccionar las nuevas columnas por nombre. Ordenar el histórico por `seq` cuando interese el orden de adquisición o haya tiempos incompletos y usar `ts` válido para series temporales. Filtrar `ts > 0` en gráficas horarias. Usar agregaciones que ignoren `NULL`; para v1 descartar la temperatura cuando `tc_ok=0`, pues esas versiones podían almacenar ceros de sustitución. Mantener perfiles y PWM de arreglos en JSON o proyectarlos por índice de acuerdo con sus órdenes documentados.

### Convivencia v1/v2

Para la vista actual de la Raspberry, usar la telemetría más reciente por `seq` del dispositivo. Mostrar `estado` como fase de la tostadora. El tópico retenido `estado` informa la conexión `online/offline`. Mostrar `t_trans_s` y `t_rest_s` en minutos y segundos, usando `t_enfr_s` para la cuenta regresiva durante `COOLDOWN` y `ts` para la hora de la muestra. Para históricos que omitan un campo, mostrar «sin dato». Ocultar la tarjeta de peso en la vista actual y retirar el control de tara.

Para almacenar las mediciones del BME280 en la Raspberry Pi, añadir las tres columnas `REAL` que admiten `NULL` a la tabla de telemetría. Leer cada valor con `dict.get` en el receptor y exponerlo en las consultas y en la interfaz como temperatura ambiente, presión y humedad relativa.

Los campos escalares existentes conservan sus nombres. `temp_c`, `peso_g`, `volt_v`, `corr_a` y `pot_w` pasan a admitir `null`. `tc_ok` adquiere un criterio más estricto en v2. Los eventos v1 pueden omitir `tc_ok`. No usar `ver` como parte de la clave de deduplicación. En despliegue, migrar primero SQLite y el consumidor, después instalar el ESP32. Si se revierte a firmware v1 después de producir registros v2, su lector de 512 B puede truncarlos. Descargar y preservar esos pendientes con firmware v2 antes de volver a una imagen v1.

## Archivos de esta entrega

| Archivo o grupo | Cambio |
|---|---|
| `codigo/firmware/main/main.c`, `codigo/firmware/main/CMakeLists.txt` | Captura de diagnósticos, enrutamiento de eventos y registro del serializador. |
| `codigo/firmware/main/telemetry_v2.c`, `codigo/firmware/main/telemetry_v2.h` | Esquema v2, serialización acotada y política de validez. |
| `codigo/firmware/components/roaster_fsm/roaster_fsm.c`, `codigo/firmware/components/roaster_fsm/include/roaster_fsm.h` | Copia coherente de perfiles y PWM para telemetría. |
| `codigo/firmware/components/sensor_bme280/` | Adquisición I²C y compensación de temperatura ambiente, presión y humedad relativa. |
| `codigo/firmware/components/sensor_ina226/`, `codigo/referencias/main_backup_sources/`, scripts `setup_components.py` | Retiro del driver INA226 y sus referencias de código y configuración. |
| `codigo/firmware/components/rtc_ds3231/rtc_ds3231.c`, `codigo/firmware/components/rtc_ds3231/include/rtc_ds3231.h` | Lectura conjunta de OSF y temperatura interna para diagnóstico. |
| `codigo/firmware/components/data_store/data_store.c`, `codigo/firmware/components/data_store/include/data_store.h` | Escritura CSV continua, reenvío CSV y JSONL históricos, recorrido de archivos y métricas sin espera. |
| `codigo/firmware/components/mqtt_manager/mqtt_manager.c`, `codigo/firmware/components/mqtt_manager/include/mqtt_manager.h` | Buffer de salida y snapshot de latencia PUBACK. |
| `codigo/firmware/components/wifi_manager/wifi_manager.c`, `codigo/firmware/components/wifi_manager/include/wifi_manager.h` | Snapshot coherente de IPv4 y conexión STA. |
| `arquitectura/CONTRATO_MQTT_V2.md`, `arquitectura/ESQUEMA_TRAMA.md` | Contrato v2 y enlace desde el contrato histórico. |

## Verificación y pendientes

**Compilación verificada con `idf.py build`, ESP-IDF v6.0.2, target `esp32`.** El binario con el BME280 en I²C1 ocupa 1.072.336 B y queda aproximadamente el 30 % de la partición de aplicación. El mapa muestra 18.591 B de `.dram0.data` y 100.232 B de `.dram0.bss`.

Las pruebas de escritorio analizaron los dos ejemplos JSON y verificaron la compensación ambiental con un vector de referencia. Al caso de tamaño extremo documentado anteriormente (1.140 B) se le añaden hasta 63 B por los campos ambientales, para un máximo conservador de 1.203 B en ese caso frente al límite de 1.215 B. Quedan pendientes las pruebas del BME280 y el consumo de memoria en ejecución. El ESP32 no se flasheó.

1. En hardware, comprobar el arranque con SD vacía y con un outbox mixto v1/v2 de más de 128 archivos. Medir latencia de arranque y de búsqueda/reenvío después de una desconexión prolongada. El escaneo inicial para recuperar `seq` lee los archivos persistidos y puede alargar el arranque.
2. Medir heap mínimo y mayor bloque libre con Wi‑Fi y MQTT conectados. Revisar `pila_b` en funcionamiento, rotación, remontaje, reconexión y llenado de la ventana QoS 1. El mapa del enlazador mide memoria estática, no el pico de uso en ejecución.
3. Probar corte de alimentación, extracción y reinserción de SD, secuencias discontinuas y reenvío mixto. Véase `CORRECCION_STORE_FORWARD.md` para el seguimiento por posición.
4. Desconectar sensores por separado y comprobar `null` y validez. Probar el BME280 en I²C1 con OLED y RTC operando en I²C0 y comprobar que el MAX6675 en SPI3 siga leyendo durante las escrituras de la microSD en SPI2.
5. Probar el consumidor con duplicados, orden de llegada mixto, `ts=0`, v1 sin campos nuevos, v2 con objetos nulos y payloads de tamaño máximo. Validar los cuatro comandos de operación más usados y la retención del estado en una instalación de prueba.

Referencias de componentes. [MAX6675](https://www.analog.com/media/en/technical-documentation/data-sheets/MAX6675.pdf), [BME280](https://www.bosch-sensortec.com/media/boschsensortec/downloads/datasheets/bst-bme280-ds002.pdf), [DS3231](https://www.analog.com/media/en/technical-documentation/data-sheets/DS3231.pdf) y [ESP-IDF FreeRTOS](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/system/freertos_idf.html).
