# Conexiones del ESP32

Asignaciones del [firmware vigente](../codigo/firmware/components/config_pins/include/config_pins.h). Los números de las tablas corresponden a GPIO, independientemente de cómo estén rotulados en la placa.

## Reloj RTC DS3231

| Pin del módulo | Conexión al ESP32 |
|---|---|
| `SDA` | GPIO 21 |
| `SCL` | GPIO 22 |
| `GND` | GND común |
| `VCC` | 3V3 si el módulo admite alimentación a 3,3 V |

Bus I²C0 compartido con la pantalla OLED. Dirección `0x68`.

## Pantalla OLED SSD1306

| Pin del módulo | Conexión al ESP32 |
|---|---|
| `SDA` | GPIO 21 |
| `SCL` | GPIO 22 |
| `GND` | GND común |
| `VCC` | 3V3 si el módulo admite alimentación a 3,3 V |

Bus I²C0 compartido con el RTC. El firmware prueba las direcciones `0x3C` y `0x3D`.

## Sensor BME280

| Pin del módulo | Conexión |
|---|---|
| `SDA` o `SDI` | GPIO 16 |
| `SCL` o `SCK` | GPIO 33 |
| `GND` | GND común |
| `VCC` o `3V3` | 3V3 en el módulo compatible con alimentación a 3,3 V |
| `CSB`, si está expuesto y sin fijar en el módulo | Nivel alto de la lógica del sensor (`VDDIO`) para seleccionar I²C |
| `SDO`, si está expuesto y sin fijar en el módulo | GND para `0x76` o `VDDIO` para `0x77` |

Bus I²C1 dedicado. El firmware prueba ambas direcciones. [Hoja de datos del BME280](https://www.bosch-sensortec.com/media/boschsensortec/downloads/datasheets/bst-bme280-ds002.pdf#page=32)

## Adaptador microSD

| Pin del adaptador | Conexión al ESP32 |
|---|---|
| `CS` o `SS` | GPIO 5 |
| `SCK` o `CLK` | GPIO 18 |
| `MISO` o `DO` | GPIO 19 |
| `MOSI` o `DI` | GPIO 23 |
| `GND` | GND común |
| `VCC` | 3V3 para lectores de 3,3 V. Una alimentación de 5 V requiere un adaptador que especifique esa entrada y señales compatibles con la lógica de 3,3 V del ESP32. |

Bus SPI2 dedicado a la microSD.

## Termocupla tipo K y módulo MAX6675

| Pin del módulo | Conexión |
|---|---|
| `CS` | GPIO 15 |
| `SCK` o `CLK` | GPIO 17 |
| `SO` o `DO` | GPIO 35 |
| `GND` | GND común |
| `VCC` | 3V3 si el módulo admite alimentación a 3,3 V |
| `T+` | Positivo de la termocupla tipo K |
| `T−` | Negativo de la termocupla tipo K |

Bus SPI3 dedicado al MAX6675. La sonda se conecta a los bornes del módulo y el bus usa únicamente reloj, datos de salida y selección.

## Pulsadores

| Función | Primer terminal | Segundo terminal | Pull-up |
|---|---|---|---|
| Inicio / paro | GPIO 13 | GND | Interno, habilitado por el firmware |
| Pausa / continuar | GPIO 39 (`VN`) | GND | Resistencia externa entre GPIO 39 y 3V3 |
| Modo / perfil | GPIO 36 (`VP`) | GND | Resistencia externa entre GPIO 36 y 3V3 |

Los tres pulsadores se activan al llevar la entrada a GND. GPIO 36 y 39 carecen de pull-up interno. [Control de pulsadores](../codigo/firmware/components/button_controller/button_controller.c) · [Referencia GPIO de Espressif](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/peripherals/gpio.html)

## Puente H BTS7960 del motor del tambor

| Pin de control del driver | Conexión al ESP32 |
|---|---|
| `RPWM` | GPIO 26 |
| `LPWM` | GPIO 27 |
| `R_EN` | GPIO 14 |
| `L_EN` | GPIO 32 |
| `GND` de control | GND común |

## Driver D4184 del blower

| Pin de control del driver | Conexión al ESP32 |
|---|---|
| Entrada `PWM` | GPIO 25 |
| `GND` de control | GND común |

## Driver del calefactor PTC

| Pin de control del driver | Conexión al ESP32 |
|---|---|
| Entrada `PWM` | GPIO 4 |
| Retorno de control del driver | Referencia de GND según la interfaz del driver |

Los GPIO del motor, blower y PTC son señales de control. La alimentación y los bornes de las cargas pertenecen a sus etapas de potencia.

## Consola serie

| Señal de la placa | Asignación |
|---|---|
| `TX0` | GPIO 1, UART0 TX |
| `RX0` | GPIO 3, UART0 RX |
| USB de la placa | Acceso a la consola a través del puente USB–serie integrado |

[Configuración UART0 del firmware](../codigo/firmware/sdkconfig#L1602) · [Referencia GPIO de Espressif](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/peripherals/gpio.html)
