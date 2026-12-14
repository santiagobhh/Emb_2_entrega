# Esquemático y conexiones

[Conexiones del ESP32 por módulo](CONEXIONES_ESP32.md)

Este diagrama representa las **señales GPIO configuradas en la entrega**. La referencia para el cableado lógico es [`config_pins.h`](../codigo/firmware/components/config_pins/include/config_pins.h). Queda pendiente documentar el esquema eléctrico completo de la etapa de potencia tal como quedó montada.

![Diagrama de conexiones lógicas del ESP32](conexiones-esp32.png)

```mermaid
flowchart LR
    ESP["ESP32"]
    ESP ---|"I²C0 · SDA 21, SCL 22"| RTC["DS3231"]
    ESP ---|"I²C0 · SDA 21, SCL 22"| OLED["OLED SSD1306"]
    ESP ---|"I²C1 · SDA 16, SCL 33"| BME["BME280"]
    ESP ---|"SPI2 · SCK 18, MISO 19, MOSI 23, CS 5"| SD["Lector microSD"]
    ESP ---|"SPI3 · SCK 17, SO 35, CS 15"| TC["MAX6675 + sonda K"]
    ESP ---|"GPIO 13, 39 y 36"| BTN["Tres pulsadores"]
    ESP -->|"GPIO 26, 27, 14 y 32"| MOTOR["BTS7960 · motor del tambor"]
    ESP -->|"PWM GPIO 25"| BLOWER["D4184 · blower"]
    ESP -->|"PWM GPIO 4"| PTC["Driver del calefactor PTC"]
```

## Mapa de pines vigente

| Módulo | Pines del módulo → GPIO del ESP32 | Observación |
|---|---|---|
| DS3231 | SDA → 21, SCL → 22 | I²C0, dirección `0x68`. |
| OLED SSD1306 | SDA → 21, SCL → 22 | Comparte I²C0 con el RTC. El firmware prueba `0x3C` y `0x3D`. |
| BME280 | SDA/SDI → 16, SCL/SCK → 33 | I²C1. El firmware prueba `0x76` y `0x77`. |
| microSD | SCK → 18, DO/MISO → 19, DI/MOSI → 23, CS → 5 | SPI2 dedicado. La tensión de entrada depende del módulo lector. |
| MAX6675 | SCK → 17, SO → 35, CS → 15 | SPI3 dedicado. La termocupla K conecta a T+ y T− del módulo. |
| Inicio/paro | Pulsador → 13 y GND | Pull-up interno. |
| Pausa/continuar | Pulsador → 39 (`VN`) y GND | Pull-up externo hacia 3V3. |
| Modo/perfil | Pulsador → 36 (`VP`) y GND | Pull-up externo hacia 3V3. |
| Motor del tambor | RPWM → 26, LPWM → 27, R_EN → 14, L_EN → 32 | Señales de control del BTS7960. |
| Blower | PWM → 25 | Señal de control del D4184. |
| PTC | PWM → 4 | Señal de control. El firmware limita el ciclo de trabajo a 40 %. |

## Esquemático histórico

El [esquemático preliminar del historial](https://github.com/santiagobhh/Emb_2_entrega/blob/1ccf076d546e179ec95b678714c94e73478f3bce/docs/hardware/esquematico-historico.jpg) documenta el diseño anterior. Incluye el INA226 y el HX711 y asigna otros GPIO a la termocupla y los botones.

## Evidencias de hardware por completar

- Esquemático eléctrico definitivo o archivo CAD editable del montaje real, con la fuente, reguladores, protecciones y etapas de potencia.
- Una lista de materiales del montaje final, con modelo y tensión nominal de los módulos instalados.
- Fotografías del prototipo cableado y, si se documenta el diseño mecánico, planos o fotos del tambor y sus soportes.
