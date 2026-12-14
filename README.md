# Tostadora

El ESP32 controla la tostión, toma las mediciones y conserva la telemetría pendiente. La Raspberry Pi la recibe por MQTT y ofrece un tablero web de consulta. Un publicador independiente sincroniza SQLite con ThingSpeak.

## Documentación

| Área | Documentación |
|---|---|
| **Proceso de diseño** | [Requisitos, decisiones y evolución](proceso-de-diseno/README.md) |
| **Esquemático** | [Diagrama de conexiones y mapa de GPIO](esquematico/README.md) |
| **Arquitectura** | [Flujo de datos y contratos MQTT](arquitectura/README.md) |
| **Código** | [Firmware, gateway y referencias](codigo/README.md) |

## Código fuente

- [`codigo/firmware/`](codigo/firmware/) contiene el proyecto ESP-IDF completo. `main/` y `components/` conservan sus ubicaciones relativas dentro de ese proyecto.
- [`codigo/gateway/`](codigo/gateway/) contiene el receptor, SQLite, el dashboard y el publicador. [Procedimiento de instalación](codigo/gateway/INSTALACION.md#arranque-manual-en-garuda-o-raspberry-pi).
- [`codigo/referencias/`](codigo/referencias/) agrupa el código histórico y los scripts auxiliares de las primeras versiones.

El [historial de commits](https://github.com/santiagobhh/Emb_2_entrega/commits/main/) y las [etiquetas de versiones](https://github.com/santiagobhh/Emb_2_entrega/tags) permiten revisar la evolución del código. La documentación de `main` enlaza cada parte desde un solo lugar.
