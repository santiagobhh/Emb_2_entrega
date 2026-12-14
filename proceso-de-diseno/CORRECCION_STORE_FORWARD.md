# Corrección del bloqueo MQTT store-and-forward

## Causa raíz

En el gestor anterior, un PUBACK marcaba la entrada asociada a `message_id`, pero la entrada seguía ocupando ventana hasta que su `seq` fuera exactamente `ack_seq + 1`. Con `ack_seq=0` y el primer registro disponible de la SD con un `seq` mayor que 1, ni ese registro ni los siguientes podían retirarse. Al llenarse las ocho entradas, el envío se detenía. La recuperación de diez segundos también quedaba inactiva, porque solo buscaba entradas **sin** PUBACK. La conexión siguió atendiendo el keepalive. Esto explica que se vean `PINGREQ` y `PINGRESP` sin nuevos `PUBLISH`.

Había otros dos riesgos. El selector usaba una única cota numérica para SD, caché y RAM, aunque el orden físico de los archivos puede diferir del orden de `seq`. Además, el callback podía recibir un PUBACK antes de que la tarea registrara el ID devuelto por el envío. Si `data_store_mark_acked()` devolvía timeout de mutex, el gestor ya había retirado la entrada y no reintentaba guardar el progreso.

## Solución

1. **Ventana de ocho publicaciones en orden de envío.** Cada entrada guarda el `message_id`, el registro seleccionado y su marca de tiempo. `MQTT_EVENT_PUBLISHED` solo entrega un aviso por cola. La tarea MQTT registra el ID devuelto por `esp_mqtt_client_enqueue()` y después procesa las notificaciones. Solo retira el prefijo de entradas que recibieron PUBACK. Un hueco entre dos valores de `seq` no impide retirarlas. Una confirmación fuera de orden espera a que se confirme el envío anterior. Si el almacén está ocupado, la entrada confirmada conserva su espacio y se vuelve a aplicar.
2. **Identidad del paquete y recuperación de la conexión.** ESP-MQTT usa IDs incrementales. El `online` retenido tiene una asociación propia. Una colisión detectada suspende el procesamiento de confirmaciones y recrea el cliente, incluidos su aviso de PUBACK pendiente y sus copias internas de paquetes. Durante una reconexión normal se conserva la ventana asociada al cliente y su capacidad de retransmitir. Si pasan diez segundos conectado sin el PUBACK requerido para progresar, se recrea el cliente y se releen los registros aún pendientes. Una retransmisión tras un fallo puede producir duplicados, que el receptor deduplica por `(device_id, seq)`. [Referencia de ESP-MQTT](https://docs.espressif.com/projects/esp-mqtt/en/latest/esp32/#mqtt-message-retransmission)
3. **Selección de la SD por posición.** El selector recorre los archivos JSONL por índice y cada archivo por desplazamiento de byte. Usa el último envío SD en vuelo y el checkpoint confirmado para determinar desde dónde leer. Un registro histórico con `seq` menor que el de un archivo anterior sigue siendo elegible. Tras un fallo de lectura se reintenta el montaje, sin saltar a otro archivo para confirmar el resto. Se conservan los archivos con líneas dañadas. Las líneas reconocibles de v1 y v2 se transmiten con su JSON original.
4. **Checkpoint ligado a la tarjeta.** NVS conserva `tost_store/ack_pos_v2` con identidad del CID, índice de archivo, desplazamiento final de línea, último `seq` de esa posición y máximo `seq` confirmado observado. Al remontar se valida la identidad y, si el archivo que contiene la posición existe, se verifica la coincidencia de secuencia y desplazamiento. Una posición que pertenece a otro montaje no mueve el cursor actual. Se guarda como lote cada diez confirmaciones de SD o después de 30 s, y se intenta guardar también antes del remontaje. Si faltan los últimos datos de progreso tras un corte, el firmware puede reenviar. Se conserva el valor legado `ack_seq` de NVS como prueba de los prefijos numéricos que el firmware antiguo ya había confirmado. Durante esta migración ese valor se lee sin sobrescribirlo.
5. **Respaldo RAM independiente.** La RAM se selecciona cuando la SD no tiene otro registro elegible o no está montada. Se retira solo el registro RAM cuyo `seq` corresponde al PUBACK. Si el registro ya pasó a la SD antes de llegar el PUBACK, permanece elegible desde la SD y puede reenviarse. El progreso de RAM no salta históricos de una tarjeta desconectada. Si el anillo se llena, los registros existentes se conservan y se registra el rechazo de la muestra nueva.
6. **Contador y retención.** Se conserva el contador existente. El arranque parte del mayor límite recuperable entre `seq_hint`, la SD, el ACK legado y el máximo confirmado persistido. Antes de publicar una secuencia que excede `seq_hint`, se reserva en NVS un bloque de hasta 32 números. Un reinicio puede dejar números sin usar. La ventana tolera esos huecos. La retención automática puede retirar únicamente archivos íntegros cubiertos por un checkpoint duradero de esa misma tarjeta o por el ACK legado. Las dos inicializaciones de NVS conservan el contenido si la inicialización falla.

`sd.ack_seq` conserva su nombre y tipo en el JSON v2 y muestra el mayor `seq` confirmado observado. Puede quedar por encima de un histórico que todavía se esté reproduciendo. Los signos de progreso son las líneas `Retirado` y `ACK SD persistido`, que muestran la posición concreta. Credenciales, tópicos, QoS, tamaños de JSON y formato de telemetría y eventos conservan su configuración.

## Sincronización y diagnóstico

| Operación | Protección |
|---|---|
| Asociación de ID, orden y liberación de la ventana | Propiedad exclusiva de `mqtt_task`. El callback encola el ID y la hora del PUBACK sin esperar. |
| Métricas PUBACK expuestas a telemetría | Mutex breve, sin llamadas a ESP-MQTT o al almacenamiento bajo ese mutex. |
| Selección, archivo activo, SD y confirmaciones | `s_store_mutex` primero y mutex SD después. La espera del escritor mantiene su registro local hasta obtener acceso. |
| Contador de registros y marcas de tiempo | Mutex corto de `seq` y sección crítica breve para las marcas de tiempo de muestra. |

El monitor incluye `Seleccionado`, `PUBLISH QoS1 encolado`, `PUBACK`, `Retirado` y `ACK SD persistido`. La publicación registra la secuencia, el origen, la posición SD y la ocupación de la ventana, según corresponda. `PUBLISH QoS1 encolado` marca la entrega al cliente ESP-MQTT. La evidencia de aceptación por el broker es `PUBACK` para el mismo ID. El resumen periódico también muestra el resultado más reciente de la selección y la ocupación actual.

## Archivos modificados

| Archivo | Cambio |
|---|---|
| `codigo/firmware/components/data_store/data_store.c`, `codigo/firmware/components/data_store/include/data_store.h` | Selección física SD, retiro por identidad RAM, checkpoint NVS, retención y sincronización. |
| `codigo/firmware/components/mqtt_manager/mqtt_manager.c` | Ventana ordenada, asociación de ID, manejo de PUBACK y reintentos con logs. Se conserva la interfaz pública de `mqtt_manager.h`. |
| `codigo/firmware/components/sdcard_logger/sdcard_logger.c`, `codigo/firmware/components/sdcard_logger/include/sdcard_logger.h` | Identidad del medio bajo mutex SD. |
| `codigo/firmware/main/main.c`, `codigo/firmware/components/wifi_manager/wifi_manager.c` | Se elimina el borrado automático de NVS ante un error de inicialización. |
| `sdkconfig` | IDs MQTT incrementales. |
| `proceso-de-diseno/CORRECCION_STORE_FORWARD.md` | Causa, solución y verificación. |

## Pruebas realizadas y pendientes

En una prueba de escritorio, se reprodujo la condición anterior con ocho PUBACK y un hueco desde cero. Se probaron las ramas de retiro y selección del código mediante una adaptación de sus funciones C a JavaScript con almacén simulado. La ventana se liberó al confirmar la cabecera, conservó las confirmaciones fuera de orden y volvió a aplicar el ACK después de un timeout de mutex. También se comprobó el retiro de una notificación de un montaje anterior sin mover su posición y la selección de históricos con `seq` desordenados entre archivos y dentro de un mismo archivo. Se simuló la reanudación desde una posición durable y un fallo de lectura que debía detener la selección de SD. Se revisaron estáticamente el retiro exacto de RAM, la saturación y la asociación por ID.

**Compilación.** `idf.py build` completó con ESP-IDF v6.0.2 para `esp32`. Binario de 1.070.080 B y 30 % libre en la partición de aplicación. El binario quedó listo para carga manual. No se flasheó la placa.

**Prueba en placa pendiente.** Restaurar una sesión con la microSD actual y comprobar que llegan históricos v1 y que SQLite retoma el avance de v2 por encima de 4669. Buscar en serie más de ocho publicaciones seguidas con sus `PUBACK` y `Retirado`. Repetir con la SD extraída y reinsertada, con un corte eléctrico antes de persistir un lote y con una desconexión MQTT. Comprobar que la reanudación conserva los registros y que SQLite deduplica los reenvíos. La primera enumeración lee los archivos presentes y puede tardar con un histórico grande. El respaldo RAM es volátil y de capacidad finita. Si se alternan tarjetas, el único checkpoint SD en NVS puede reemplazarse y provocar reenvíos al volver a la anterior.
