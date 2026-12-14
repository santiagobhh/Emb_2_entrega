# Proceso de diseño

## Objetivos y decisiones

| Objetivo técnico | Decisión registrada | Evidencia en el proyecto |
|---|---|---|
| Operar la tostadora desde el equipo local | Mantener el control térmico, los perfiles y los actuadores en el ESP32. | [Máquina de estados](../codigo/firmware/components/roaster_fsm/roaster_fsm.c) |
| Separar el control físico de la visualización | Sustituir el servidor web embebido por MQTT. El dashboard del gateway se consolidó como herramienta de consulta. | [Evolución por versiones](EVOLUCION.md) |
| Conservar la hora y la telemetría durante interrupciones | Usar el RTC para la hora de origen y almacenar las tramas para reenviarlas desde el último avance confirmado. | [Servicio de hora](../codigo/firmware/components/time_service/time_service.c) · [Corrección del reenvío](CORRECCION_STORE_FORWARD.md) |
| Separar las señales de la termocupla y el lector de tarjetas | Asignar buses SPI independientes al MAX6675 y a la microSD. El BME280 también tiene un I²C dedicado. | [Diagrama y mapa de pines](../esquematico/README.md) |
| Reducir el tiempo de activación del calefactor | Aplicar un techo del 40 % de PWM en el controlador del PTC. | [Límite configurado](../codigo/firmware/components/config_pins/include/config_pins.h#L108) · [Controlador](../codigo/firmware/components/actuators/actuators.c#L182) |

## Implementación y verificación

La [cronología de commits y etiquetas](EVOLUCION.md) documenta el paso del primer firmware a la versión con MQTT, persistencia y gateway. La [arquitectura de la entrega](../arquitectura/README.md) presenta los módulos integrados. Las [métricas del ESP32](../arquitectura/METRICAS_ESP32.md) y las [pruebas automatizadas del gateway](../codigo/gateway/test_gateway.py) documentan las comprobaciones técnicas.

## Maqueta armada

![Vista general de la maqueta armada](maqueta-armada.png)

## Documentación del prototipo pendiente

- Esquema eléctrico del montaje final, con alimentación, etapa de potencia y protecciones.
- Lista de materiales de la variante montada y documentación mecánica del tambor.
- Registro de los ensayos físicos con fecha, versión, condiciones, mediciones y resultados observados.
