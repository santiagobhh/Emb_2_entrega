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

## Cómo llega una muestra al dashboard

1. El [firmware](../../main/main.c) registra la hora de origen y el estado de la [máquina de estados](../../components/roaster_fsm/roaster_fsm.c). La telemetría periódica tiene un intervalo nominal de 2 segundos.
2. El [almacén del ESP32](../../components/data_store/data_store.c) guarda las tramas nuevas en CSV y conserva compatibilidad de lectura con registros JSONL históricos. La cola usa RAM como respaldo cuando falta la tarjeta.
3. El [gestor MQTT](../../components/mqtt_manager/mqtt_manager.c) reenvía lo pendiente con QoS 1. Al procesar un PUBACK, el ESP32 avanza su confirmación de entrega al broker.
4. El [receptor](../../raspberry_mqtt_v2_actualizado/subscriber.py) valida las tramas v1/v2, deduplica por dispositivo y secuencia y guarda la hora de origen y la de recepción en [SQLite](../../raspberry_mqtt_v2_actualizado/schema.sql).
5. [Flask](../../raspberry_mqtt_v2_actualizado/app.py) sirve la página y la API de solo lectura. El [JavaScript](../../raspberry_mqtt_v2_actualizado/static/dashboard.js) consulta cada 5 segundos, actualiza la tabla y la gráfica y muestra el contador de pendientes.
6. El [publicador](../../raspberry_mqtt_v2_actualizado/thingspeak_publisher.py) ordena los pendientes, los manda por HTTPS en lotes y coteja hora, identidad y valores con una lectura de ThingSpeak. La confirmación de nube queda en `thingspeak_entregas`.

## Dónde ampliar

- [Contrato MQTT v2: tópicos, campos y compatibilidad](../CONTRATO_MQTT_V2.md).
- [Corrección de la ventana de envío y reanudación](../CORRECCION_STORE_FORWARD.md).
- [Arquitectura, instalación y matriz de la rúbrica del gateway](../../raspberry_mqtt_v2_actualizado/RUBRICA_FINAL.md).
