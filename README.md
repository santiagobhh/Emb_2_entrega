# Tostadora de café IoT

El ESP32 controla la tostión, toma las mediciones y conserva la telemetría pendiente. La Raspberry Pi la recibe por MQTT y ofrece un tablero web de consulta. Un publicador independiente sincroniza SQLite con ThingSpeak.

## Documentación

| Área | Documentación |
|---|---|
| **Esquemático y pines del montaje** | [Hardware: mapa de conexiones vigente y esquemático histórico](docs/hardware/README.md) |
| **Arquitectura y flujo de datos** | [Diagrama ESP32, Raspberry Pi y ThingSpeak](docs/arquitectura/README.md) |
| **Proceso de diseño y versiones** | [Decisiones de diseño y evolución por commit](docs/diseno/EVOLUCION.md) |
| **Pruebas y sustentación** | [Guía de sustentación, métricas y evidencia disponible](docs/verificacion/README.md) |
| **Instalación del gateway** | [Arranque del receptor, dashboard y publicador](raspberry_mqtt_v2_actualizado/RUBRICA_FINAL.md#arranque-manual-en-garuda-o-raspberry-pi) |

## Código fuente

- [`main/`](main/) y [`components/`](components/) contienen el firmware ESP-IDF.
- [`raspberry_mqtt_v2_actualizado/`](raspberry_mqtt_v2_actualizado/) contiene el receptor, SQLite, el dashboard y el publicador.
- [`docs/`](docs/) contiene el contrato MQTT, las decisiones de diseño y las guías de pruebas.

El [historial de commits](https://github.com/santiagobhh/Emb_2_entrega/commits/main/) y las [etiquetas de versiones](https://github.com/santiagobhh/Emb_2_entrega/tags) permiten revisar la evolución del código. La documentación de `main` enlaza cada parte desde un solo lugar.
