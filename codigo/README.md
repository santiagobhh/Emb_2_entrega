# Código

| Carpeta | Contenido | Punto de entrada |
|---|---|---|
| [Firmware ESP32](firmware/) | Proyecto ESP-IDF, componentes, configuración de compilación y particiones. | [`CMakeLists.txt`](firmware/CMakeLists.txt) y [`main.c`](firmware/main/main.c) |
| [Gateway para Raspberry Pi](gateway/) | Receptor MQTT, esquema SQLite, dashboard Flask y publicador de ThingSpeak. | [Instalación y arranque](gateway/INSTALACION.md#arranque-manual-en-garuda-o-raspberry-pi) |
| [Referencias históricas](referencias/) | Código anterior, copias de fuentes y scripts auxiliares. | [Inventario de referencias](referencias/README.md) |

La carpeta `firmware/` es la raíz del proyecto ESP-IDF. La compilación se ejecuta desde ese directorio.

```bash
cd codigo/firmware
idf.py build
```

El firmware requiere configurar de forma local las cabeceras de credenciales a partir de los ejemplos de [Wi‑Fi](firmware/components/wifi_manager/wifi_credentials.h.example) y [MQTT](firmware/components/mqtt_manager/mqtt_credentials.h.example). El gateway utiliza su propio [archivo de entorno de ejemplo](gateway/.env.example).

## Pruebas automatizadas

- [`test_gateway.py`](gateway/test_gateway.py) contiene las pruebas del receptor, la API, SQLite y el publicador.
- [`verificar_integracion.py`](gateway/verificar_integracion.py) compara registros guardados en SQLite y publicados en ThingSpeak.
