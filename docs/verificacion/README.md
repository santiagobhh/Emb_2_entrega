# Pruebas y evidencia

| Material | Dónde está |
|---|---|
| **Sustentación de la rúbrica final** | [Guía con los 12 criterios, comandos y evidencias](GUIA_SUSTENTACION_RUBRICA_FINAL.md) |
| **Arranque y verificación del gateway** | [Procedimiento y matriz de pruebas](../../raspberry_mqtt_v2_actualizado/RUBRICA_FINAL.md) |
| **Auditoría del firmware** | [Auditoría ESP32](../AUDITORIA_RUBRICA_ESP32.md) |
| **Pruebas del ESP32** | [Plan de pruebas](../PLAN_PRUEBAS_ESP32.md) y [pruebas documentadas](../PRUEBAS_ESP32.md) |
| **Métricas** | [Muestreo, microSD y MQTT](../METRICAS_ESP32.md) |
| **Herramientas ejecutables** | [Pruebas de escritorio del gateway](../../raspberry_mqtt_v2_actualizado/test_gateway.py) y [verificador SQLite–ThingSpeak](../../raspberry_mqtt_v2_actualizado/verificar_integracion.py) |

## Qué añadir como evidencia de la ejecución final

- Capturas del dashboard y su API desde otro equipo de la LAN.
- Logs y resultados de la prueba de cinco minutos sin Internet y de la recuperación tras apagar la Raspberry, con los intervalos, conteos y tiempos observados.
- CSV del cotejo SQLite–ThingSpeak y salida de `PRAGMA integrity_check;`.
- Registro de las pruebas físicas del ESP32 que se vayan a presentar, con fecha, versión, montaje y resultado.

Las guías y los scripts describen cómo obtener estas evidencias. Los resultados que se publiquen deben corresponder a una ejecución real y llevar el identificador del commit o la etiqueta probada. [Historial del repositorio](https://github.com/santiagobhh/Emb_2_entrega/commits/main/)
