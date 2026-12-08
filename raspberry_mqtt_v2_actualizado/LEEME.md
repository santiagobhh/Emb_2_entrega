# Sincronización del dashboard MQTT v2

La entrega final incorpora el receptor y el publicador persistente. Usa la [guía de la rúbrica final](RUBRICA_FINAL.md) para instalar esta carpeta completa. Los pasos que siguen documentan la actualización anterior del dashboard.

## Archivos que deben aplicarse

En la Raspberry, guarda una copia del `app.py` activo. Copia el [app.py actualizado](app.py) de esta carpeta sobre el `app.py` que ejecuta el dashboard. La plantilla HTML está integrada en ese archivo. Reinicia únicamente el servicio o proceso que sirve el dashboard y recarga la página. Conserva su directorio de trabajo y su entorno actual.

El receptor, el validador, el esquema y las consultas del paquete original ya guardan y exponen los campos del proceso. Conserva `subscriber.py`, `mqtt_v2.py`, `schema.sql`, `consultas.py`, la base y la configuración MQTT. El dashboard conserva sus rutas y recibe los mismos argumentos de entorno.

Para aplicar también la corrección de fase en pausa y la captura inmediata de transiciones, flashea manualmente la aplicación ESP32 compilada en este proyecto. Puedes actualizar el dashboard primero. Las muestras históricas mantienen los valores que traían al generarse.

## Auditoría del ESP32

| Fase | Comportamiento del firmware | Presentación del dashboard |
|---|---|---|
| `PREHEATING` | El transcurrido se incrementa hasta alcanzar la temperatura de precalentamiento. Los 600 s publicados en `t_cfg_s` son una referencia de interfaz. | Transcurrido y referencia. El restante aritmético de los 600 s no se muestra como plazo. |
| `CHARGING` | La FSM espera `START` y conserva el transcurrido del precalentamiento. El snapshot retiene el objetivo y la referencia de esa fase. | Estado de carga y transcurrido del precalentamiento. |
| `ROASTING` | `START` reinicia el transcurrido. `t_cfg_s` sale del perfil y `t_rest_s` sale de la FSM. La tostión automática puede pasar a enfriamiento antes de agotar el tiempo si alcanza el objetivo. | Transcurrido, configurado y restante de la tostión. |
| `PAUSED` | La FSM congela el transcurrido y restaura la fase al reanudar. El snapshot usa la fase suspendida para `paso`, `t_cfg_s` y `temp_obj_c`. | Reloj congelado y tiempos correspondientes al paso reportado. |
| `COOLDOWN` | La FSM reduce `t_enfr_s` hasta cero. Puede quedar un valor aritmético en `t_rest_s` si el tostado terminó antes del límite del perfil. | Solo cuenta regresiva de enfriamiento, tomada de `t_enfr_s`. |
| `STANDBY` y `EMERGENCY` | El enfriamiento terminado devuelve la máquina a reposo y reinicia el cronómetro. El estado de emergencia sale de la FSM. | Fase reportada y duración del próximo perfil únicamente en reposo. |

`estado`, `modo`, `paso` y los temporizadores salen del snapshot de la FSM en [roaster_fsm.c](../components/roaster_fsm/roaster_fsm.c). El serializador preserva los 46 campos existentes, incluidos `ts`, `ts_fuente`, `temp_obj_c`, `temp_precal_c`, `emergencia` y `alarmas`. El dashboard traduce etiquetas y formatea segundos. No interpola ni recalcula la fase o el tiempo restante. La cadencia del cronómetro en el ESP32 sigue siendo nominalmente de 1 s, la telemetría se genera cada 2 s y la página se refresca cada 3 s.

[main.c](../main/main.c) captura las transiciones cuando se producen y las encola sin esperar. Conserva la hora de transición y el vocabulario de eventos existente. El inicio y la reanudación hacia tostión usan `inicio_tostion`. La entrada en enfriamiento usa `enfriamiento` y el retorno a reposo usa `standby`. Se conservan también los eventos de termocupla y SD. Si una ráfaga llena la FIFO de ocho transiciones se informa en serie. La persistencia y el orden físico de reenvío siguen utilizando la cola del escritor y el checkpoint existentes.

## Cómo se distingue la vigencia

- La vista escoge la mayor `seq` de telemetría del dispositivo. La llegada tardía de una secuencia menor no desplaza el estado mostrado. Los eventos aparecen aparte.
- La conexión procede del tópico retenido `estado` y del LWT. Se rotula el último mensaje recibido como tal porque puede corresponder a una publicación histórica.
- «Proceso actual» exige nodo `online`, fuente `rtc` o `sntp`, una edad y demora de hasta 10 s, y una muestra con origen y recepción desde el último aviso de conexión. Se toleran hasta 5 s de adelanto de reloj antes de mostrar una advertencia. Una muestra vieja o anterior a ese aviso queda como histórica aunque se haya recibido hace un instante. Con el nodo desconectado, la vista conserva la última muestra como referencia.
- El criterio de vigencia depende de los relojes y de la recepción del estado retenido. Antes del LWT puede haber un intervalo en que el broker aún marque el nodo `online`. Con resolución de un segundo, un reenvío del mismo segundo que el aviso de conexión puede ser indistinguible de una muestra ordinaria. Al reiniciar el receptor, un aviso retenido puede clasificar temporalmente la última muestra como previa hasta que llegue la siguiente.
- Las filas v1 admitidas por el receptor actual conservan su estado y temporizadores disponibles. Los campos v2 ausentes aparecen como «Sin dato». La tarjeta de peso y el botón de tara se retiraron junto con el HX711.

## Verificación

- Se ejecutó `idf.py build` con ESP-IDF 6.0.2. No se flasheó el ESP32.
- Se probó el dashboard con Flask y Jinja reales, SQLite temporal con el esquema adjunto y el validador v1/v2 original. Los casos cubrieron precalentamiento, carga, pausa de ambas fases, tostión, enfriamiento, reposo, emergencia, v1 sin campos v2, reenvío con secuencia menor, muestra previa al aviso de conexión, historial, desconexión, hora sin sincronizar y reloj adelantado. La publicación de comandos se simuló y no se enviaron comandos al equipo.
- Queda por verificar en el equipo físico. Con la potencia de actuadores desconectada, probar precalentamiento, dos cambios de fase dentro de un intervalo de telemetría, pausa/reanudación de la tostión, enfriamiento y retorno a espera. Comparar los eventos y el dashboard con la consola del ESP32. Probar corte de red y reconexión con filas de microSD para comprobar los rótulos de historial y vigencia.
