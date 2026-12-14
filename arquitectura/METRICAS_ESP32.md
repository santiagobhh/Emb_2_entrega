# Métricas de firmware ESP32

Las métricas adicionales salen por consola serie. Los mensajes MQTT conservan sus 46 campos y las tramas v1/v2 ya almacenadas conservan su payload.

| Etiqueta y campo | Unidad y ventana | Interpretación |
|---|---|---|
| `MET_MUESTREO` · `n`, `periodo_us_min`, `periodo_us_prom`, `periodo_us_max` | Intervalos y µs. Ventanas de aproximadamente 30 s. | Diferencia monotónica entre snapshots válidos consecutivos de la FSM capturados por la tarea de telemetría. La referencia es 2.000.000 µs. Un snapshot omitido puede ampliar el siguiente intervalo. |
| `MET_MUESTREO` · `jitter_us_prom`, `jitter_us_max` | µs. Misma ventana. | Promedio y máximo de `abs(periodo_us − 2000000)`. Grupos `con_io_outbox` y `sin_io_outbox`. Se clasifica con E/S cuando la generación cambia entre capturas o una operación ya estaba activa en la captura inicial. Con `n=0` aún no hay datos para ese grupo. |
| `MET_MUESTREO` · `snapshots_omitidos` | Capturas. Acumulado desde el arranque. | Intentos de lectura de la FSM sin snapshot válido. Aún no se asignaba una secuencia de telemetría. |
| `MET_SD` · `generados`, `encolados` | Tramas. Acumulado desde el arranque. | Intentos de generar telemetría o eventos y tramas admitidas por la cola del escritor. Incluye ambos tipos de mensaje y excluye registros históricos ya presentes al arrancar. |
| `MET_SD` · `descartes_precola`, `descartes_almacen` | Tramas. Acumulado desde el arranque. | Rechazos de secuencia/serialización/validación y descartes por saturación de cola o del anillo RAM, respectivamente. Para el total de descartes sumar ambos deltas. `sd.descartes` en MQTT conserva los descartes de almacenamiento. |
| `MET_SD` · `lineas_flush` | Líneas. Acumulado desde el arranque. | Appends a JSONL con `fflush` correcto, incluyendo las líneas drenadas de RAM. La garantía de corte depende todavía de `fsync` y del medio físico. |
| `MET_SD` · `io_n`, `io_us_prom`, `io_us_max`, `fsync_errores` | Operaciones, µs y errores. Acumulados desde el arranque. | Duración de append/flush, sincronización y cierre según la ruta ejecutada. El tiempo agrupa el `fsync` que se ejecutó dentro de la operación. El contador de errores observa fallos devueltos por `fsync`. |
| `MET_SD` · `ram`, `remontajes` | Registros y montajes. | Ocupación del anillo al capturar y número de remontajes exitosos desde el arranque. |
| `MET_MQTT` · `encolados`, `puback` | Publicaciones y confirmaciones. Acumulados desde el arranque. | Admisiones de telemetría/eventos a la ventana MQTT y PUBACK asociados a la ventana. El estado retenido y LWT quedan fuera de este conteo. |
| `MET_MQTT` · `reenvios_encolados`, `reenvios_puback` | Publicaciones y confirmaciones. Acumulados desde el arranque. | Subconjunto admitido por la aplicación con `seq` menor o igual al máximo conocido al conectar. Se etiqueta `pendiente_previo=1` al seleccionar para la ventana y se conserva en el slot para su PUBACK. Describe el backlog conocido, incluidos registros históricos. |
| `MQTT_MGR` · `tx_ultima`, `muestra->PUBACK`, `prom`, `max` | ms. Último o acumulado desde el arranque. | Desde admisión de aplicación al cliente hasta callback PUBACK. La latencia de muestra empieza al entregar al escritor, si la secuencia aún está en el historial reciente. Consultar `muestra_ms_valida` en el resumen. Incluye espera en el cliente y transporte. |

## Cómo interpretar las mediciones

- El resumen de almacenamiento se intenta sin esperar por el mutex y puede aparecer más tarde si el escritor está ocupado. Los contadores se leen de forma diagnóstica y se pueden observar entre dos pasos de una misma trama.
- Los tiempos SD y la clasificación de jitter abarcan append, sincronización y cierre instrumentados del outbox. La lectura histórica, las búsquedas, las operaciones del CSV de interfaz y el tiempo de espera de mutex quedan fuera de ese marcador. Una diferencia entre grupos muestra asociación temporal y no atribuye por sí sola una causa.
- Las tasas se calculan con diferencias de contadores entre marcas de la misma sesión de arranque. Los contadores vuelven a cero después de reiniciar. Las ventanas de muestreo se reinician con cada resumen. Para combinar promedios de ventanas, ponderar por `n`.
- Los reenvíos contabilizan intentos de la aplicación, con posibles duplicados. Quedan fuera las retransmisiones internas de ESP-MQTT y los slots que ya estaban en vuelo antes de reconectar. Las secuencias descubiertas después del marcador de conexión pueden quedar fuera de ese subconjunto. Para la prueba de cobertura usar identidades del JSONL y observaciones por secuencia.
- Un PUBACK indica que el **broker** aceptó la publicación QoS 1. Avance de la posición, guardado del checkpoint en NVS y confirmación de SQLite se evidencian por separado. Solo una consulta a la tabla receptora después de una escritura confirma la persistencia de la fila en SQLite.

La cobertura de reenvío se calcula a partir de las tramas almacenadas y sus confirmaciones MQTT. La persistencia y la publicación posterior se comprueban por separado con SQLite y el [verificador de integración](../codigo/gateway/verificar_integracion.py).
