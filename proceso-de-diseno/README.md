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

![Detalle del ESP32 y su cableado en la protoboard](conexiones-protoboard.jpg)

[Esquemático y mapa de conexiones GPIO](../esquematico/README.md)

## Lista de materiales

La tabla conserva los componentes registrados en la primera entrega e incorpora la Raspberry Pi del gateway. La celda de carga con HX711 y el INA226 corresponden al inventario de la primera entrega.

| Designador | Componente | Cantidad | Tipo de material |
|---|---|---:|---|
| LC1 | Celda de carga de 5 kg con HX711 | 1 | Metal / Semiconductor |
| PSU_REG | Convertidor reductor DC-DC XL4015 de 5 A | 1 | Semiconductor |
| DRV_MOS1 | Módulo driver MOSFET optoacoplado de 600 W | 1 | Semiconductor / Metal |
| DRV_H | Módulo driver puente H BTS7960 de 43 A | 1 | Semiconductor / Metal |
| DRV_MOS2 | Módulo driver MOSFET D4184 PWM de 400 W | 2 | Semiconductor |
| SRV1 | Servomotor digital MG996R con piñonería metálica | 2 | Metal / Polímero |
| PWR_SENS | Sensor INA226 I²C de corriente y potencia | 1 | Semiconductor |
| MOT1 | Motorreductor de 12 V, 30 RPM y 25 kg·cm | 1 | Metal / Cobre |
| HEAT1 | Resistencia calefactora cerámica PTC de 12 V y 150 W | 1 | Cerámica / Aluminio |
| PSU1 | Fuente de poder industrial de 12 V, 25 A y 300 W | 1 | Metal / Electrónica |
| FAN1 | Soplador centrífugo Delta BG0903 de 12 V | 1 | Polímero / Cobre |
| TC1 | Termocupla tipo K con módulo MAX6675 | 1 | Metal / Semiconductor |
| RTC1 | Módulo de reloj RTC DS3231 I²C | 1 | Semiconductor |
| SD1 | Módulo adaptador de tarjeta microSD SPI | 1 | Semiconductor |
| MCU1 | Módulo ESP32 DevKit V1 | 2 | Semiconductor |
| CAB1 | Cableado de potencia, señales y conectores | 1 lote | Cobre / Polímero |
| DRV_MOS3 | Módulo driver MOSFET adicional | 1 | Semiconductor |
| ESTR1 | Maqueta con estructura metálica y tambor giratorio | 1 | Metal / Chapa |
| LOG1 | Envío y flete de componentes | 1 lote | Varios / Logística |
| RPI1 | Raspberry Pi para el gateway MQTT | 1 | Electrónica |

## Informe de la primera entrega

[Informe de la primera entrega de octubre (PDF)](informe-entrega-1-octubre.pdf)
