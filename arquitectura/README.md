# Arquitectura de la tostadora

```mermaid
flowchart LR
    subgraph placa["ESP32"]
        RTC["DS3231: hora de origen"]
        SENS["MAX6675 y BME280"]
        APP["Máquina de estados y telemetría"]
        SD["Cola persistente microSD"]
        RTC --> APP
        SENS --> APP
        APP --> SD
        APP --> ACT["Drivers del motor, blower y PTC"]
    end
    subgraph gateway["Raspberry Pi"]
        MQ["Mosquitto"]
        RX["subscriber.py"]
        DB[("SQLite WAL")]
        WEB["app.py · Flask"]
        TX["thingspeak_publisher.py"]
        MQ --> RX --> DB
        DB --> WEB
        DB --> TX
    end
    SD -->|"MQTT QoS 1"| MQ
    MQ -.->|"PUBACK · avance de la cola"| SD
    WEB -->|"HTML y API incremental"| PC["Navegador en la LAN"]
    TX -->|"HTTPS · lotes"| TS["ThingSpeak"]
    TS -.->|"Lectura para cotejar la entrega"| TX
```

## Flujo de telemetría

1. El [firmware](../codigo/firmware/main/main.c) registra la hora de origen y el estado de la [máquina de estados](../codigo/firmware/components/roaster_fsm/roaster_fsm.c). La telemetría periódica tiene un intervalo nominal de 2 segundos.
2. El [almacén del ESP32](../codigo/firmware/components/data_store/data_store.c) guarda las tramas nuevas en CSV y conserva compatibilidad de lectura con registros JSONL históricos. La cola usa RAM como respaldo cuando falta la tarjeta.
3. El [gestor MQTT](../codigo/firmware/components/mqtt_manager/mqtt_manager.c) reenvía lo pendiente con QoS 1. Al procesar un PUBACK, el ESP32 avanza su confirmación de entrega al broker.
4. El [receptor](../codigo/gateway/subscriber.py) valida las tramas v1/v2, deduplica por dispositivo y secuencia y guarda la hora de origen y la de recepción en [SQLite](../codigo/gateway/schema.sql).
5. [Flask](../codigo/gateway/app.py) sirve la página y la API de solo lectura. El [JavaScript](../codigo/gateway/static/dashboard.js) consulta cada 5 segundos, actualiza la tabla y la gráfica y muestra el contador de pendientes.
6. El [publicador](../codigo/gateway/thingspeak_publisher.py) ordena los pendientes, los manda por HTTPS en lotes y coteja hora, identidad y valores con una lectura de ThingSpeak. La confirmación de nube queda en `thingspeak_entregas`.

## Referencias técnicas

- [Contrato MQTT v2: tópicos, campos y compatibilidad](CONTRATO_MQTT_V2.md).
- [Esquema histórico de MQTT v1](ESQUEMA_TRAMA.md).
- [Corrección de la ventana de envío y reanudación](../proceso-de-diseno/CORRECCION_STORE_FORWARD.md).
- [Instalación y operación del gateway](../codigo/gateway/INSTALACION.md).
- [Métricas del ESP32](METRICAS_ESP32.md).
