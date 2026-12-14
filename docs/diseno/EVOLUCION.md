# Proceso de diseño y evolución

Esta cronología se basa en los commits y las etiquetas del repositorio. Las comparaciones en GitHub permiten abrir los cambios registrados en cada etapa.

| Etapa | Qué quedó registrado | Evidencia |
|---|---|---|
| `v0.1-freertos` | Primera versión registrada de la tostadora con ESP32 y FreeRTOS. El proyecto incluía un servidor web dentro del ESP32. | [Código de la etapa](https://github.com/santiagobhh/Emb_2_entrega/tree/v0.1-freertos) |
| `v0.2-publicacion` | Preparación para publicar el código. Se ajustó `.gitignore` y la plantilla Wi-Fi. | [Cambios desde v0.1](https://github.com/santiagobhh/Emb_2_entrega/compare/v0.1-freertos...v0.2-publicacion) |
| `v0.3-mqtt` | El servidor web embebido se reemplazó por el gestor MQTT y se incorporaron eventos del sistema. | [Cambios desde v0.2](https://github.com/santiagobhh/Emb_2_entrega/compare/v0.2-publicacion...v0.3-mqtt) |
| `v1.0-entrega` | Se integraron telemetría v2, persistencia CSV, reenvío y gateway en Raspberry Pi con SQLite y ThingSpeak. | [Cambios desde v0.3](https://github.com/santiagobhh/Emb_2_entrega/compare/v0.3-mqtt...v1.0-entrega) |
| `v1.1.0` | La interfaz se convirtió en un monitor de solo lectura y el controlador del PTC recibió un techo de 40 % de PWM. | [Cambios desde v1.0](https://github.com/santiagobhh/Emb_2_entrega/compare/v1.0-entrega...v1.1.0) |

## Decisiones que se pueden sustentar con código

| Problema o necesidad | Decisión | Qué mostrar |
|---|---|---|
| Separar control físico, almacenamiento y publicación | El ESP32 ejecuta la máquina de estados. El gateway recibe, guarda y presenta los datos. | [Diagrama de arquitectura](../arquitectura/README.md) y [firmware](../../main/main.c). |
| Conservar el momento de adquisición durante el reenvío | Registrar el RTC como fuente de hora y guardar la recepción por separado en SQLite. | [Servicio de hora](../../components/time_service/time_service.c) y [esquema de SQLite](../../raspberry_mqtt_v2_actualizado/schema.sql). |
| Evitar conflictos de cableado entre periféricos | Separar el MAX6675 de la microSD y asignar al BME280 un bus I²C dedicado. | [Esquemático preliminar y mapa de pines actual](../hardware/README.md). |
| Retomar envíos pendientes incluso si la secuencia presenta huecos | Confirmar por orden de envío y registrar la posición confirmada de la tarjeta. | [Diagnóstico y corrección](../CORRECCION_STORE_FORWARD.md). |
| Mantener el monitoreo local al perder Internet | Separar el receptor del publicador. El dashboard consulta SQLite por LAN y el publicador recupera la cola al volver Internet. | [Arranque y pruebas del gateway](../../raspberry_mqtt_v2_actualizado/RUBRICA_FINAL.md). |
| Reducir el ciclo de trabajo del calefactor | Centralizar el techo de 40 % en el controlador del PTC. | [Límite configurado](../../components/config_pins/include/config_pins.h#L105) y [controlador](../../components/actuators/actuators.c#L182). |

Para la sustentación, abre una comparación entre dos etiquetas y señala los archivos que demuestran el cambio. El [historial completo de `main`](https://github.com/santiagobhh/Emb_2_entrega/commits/main/) incluye además las actualizaciones de documentación.
