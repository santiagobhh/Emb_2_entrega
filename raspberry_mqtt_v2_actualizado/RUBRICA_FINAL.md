# Entrega final del gateway de la tostadora

## Arquitectura

```mermaid
flowchart LR
    RTC[DS3231] --> ESP[ESP32]
    ESP --> SD[microSD CSV]
    SD -->|MQTT QoS 1| MQTT[Mosquitto en LAN]
    MQTT --> RX[subscriber.py]
    RX --> DB[(SQLite WAL)]
    DB --> WEB[Flask y dashboard LAN]
    DB --> TX[thingspeak_publisher.py]
    TX -->|HTTPS en lotes| TS[ThingSpeak]
    TS -->|Verificación por hora, identidad y valores| TX
    TX -->|Confirmaciones| DB
```

El firmware y sus tópicos se conservan. La hora del proceso llega del DS3231 a través de `ts` y se guarda como `ts_origen`. El gateway guarda por separado `ts_recepcion` para diagnóstico. Un reloj de gateway desajustado no se utiliza para construir `created_at`. HTTPS necesita que Linux recupere su hora correcta para verificar certificados cuando vuelva Internet.

## Arranque manual en Garuda o Raspberry Pi

1. Detén los procesos anteriores del dashboard y del receptor. Guarda una copia de la aplicación y un respaldo consistente de la base, por ejemplo `sqlite3 tostadora.db ".backup tostadora-respaldo.db"`. Copia a la carpeta habitual los archivos de esta entrega, incluyendo `static/dashboard.js`. Conserva tu `tostadora.db`, la configuración del broker y las credenciales privadas. El receptor agrega tablas e índices con `IF NOT EXISTS` y conserva las filas v1/v2.
2. En esa carpeta ejecuta `python3 -m venv .venv` y `.venv/bin/python -m pip install -r requirements.txt`. Si ya tienes un entorno válido puedes reutilizarlo.
3. Si aún no existe `.env`, créalo con `(umask 077; cp -n .env.example .env)`. Completa las variables del broker y, para nube, el ID y la Write API Key del canal. Para un canal privado agrega también la Read API Key. Usa el mismo `DEVICE_ID`, `THINGSPEAK_CHANNEL_ID` y `TOSTADORA_DB` en las terminales. El archivo `.env` queda excluido del repositorio. En Bash, carga las variables con `set -a; . ./.env; set +a`. Los valores con espacios o caracteres de shell necesitan comillas.
4. Inicia tu broker existente. Si ya es servicio, usa `sudo systemctl start mosquitto`. Si estás usando el archivo de prueba de Garuda, usa `mosquitto -c "$PWD/mosquitto-prueba.conf" -v`. La sesión del receptor usa un identificador estable y ACK manual. Si quieres conservar también el estado de sesión del broker entre reinicios, verifica que Mosquitto tenga persistencia habilitada y directorio de datos escribible.
5. Inicia cada proceso en su propia terminal, desde la misma carpeta y con las variables del paso 3 cargadas.

   | Orden | Comando | Comprobación |
   |---|---|---|
   | 1 | `.venv/bin/python subscriber.py` | «Base de datos lista» y nuevas líneas `[TELEM]`. |
   | 2 | `.venv/bin/python app.py` | En otro equipo de la LAN, abre `http://IP_DEL_GATEWAY:5000`. Habilita el puerto TCP 5000 solo para la red de ensayo. |
   | 3 | `.venv/bin/python thingspeak_publisher.py` | Muestra el tamaño de los lotes aceptados y, al leerlos de vuelta, las confirmaciones. |

   Puedes arrancar solo el receptor y la web durante el ensayo sin Internet. La vista incluye los controles existentes de la tostadora y debe usarse en una LAN de confianza. El endpoint incremental se comprueba con `curl -fsS 'http://IP_DEL_GATEWAY:5000/api/datos?desde_id=0'`. Usa `siguiente_id` de la respuesta en la siguiente solicitud. Las lecturas de la web son de solo lectura, con un timeout de SQLite de 1 s y respuesta 503 si temporalmente no se puede consultar la base.

## Configuración del canal ThingSpeak

Usa un canal dedicado para este dispositivo y para este mapeo de campos. Activa los ocho campos y configura sus etiquetas y unidades en las gráficas. Verifica que el evaluador tenga acceso a la vista de gráficas por el mecanismo que elijas para ese canal. La Write API Key permanece en el gateway.

| Campo | Nombre y unidad | Columna SQLite |
|---|---|---|
| 1 | Temperatura de cámara (°C) | `temp_c`, solo con `tc_ok=1` |
| 2 | Temperatura ambiente (°C) | `temp_amb_c` |
| 3 | Humedad relativa (%) | `humedad_pct` |
| 4 | Presión atmosférica (hPa) | `presion_hpa` |
| 5 | PWM calefactor (%) | `pwm_ptc` |
| 6 | PWM soplador (%) | `pwm_blw` |
| 7 | Potencia estimada (W) | `pot_est_w` |
| 8 | Tiempo transcurrido (s) | `t_trans_s` |

El publicador usa los valores originales de SQLite, omite los nulos y manda lotes de hasta 960 muestras con al menos 15 s entre envíos. `status` lleva `device_id:seq`. Ante una respuesta perdida o un reinicio, lee el canal antes de reenviar. Solo registra `confirmado` cuando identifica la misma muestra y sus valores con un `entry_id` positivo. ThingSpeak exige timestamps únicos por canal. Una colisión con una fila distinta se registra como `conflicto` y permanece en SQLite sin alterar su hora. Las muestras con hora inválida también permanecen en SQLite. Los eventos se muestran y conservan en local. [Límites y formato de escritura](https://www.mathworks.com/help/thingspeak/bulkwritejsondata.html) · [Lectura y campo status](https://www.mathworks.com/help/thingspeak/readdata.html)

## Esquema y matriz de la rúbrica

| Tabla | Clave y función |
|---|---|
| `telemetria` | `id` interno creciente para la API, `(device_id,seq)` único para la identidad MQTT, UTC de origen y recepción, columnas v1/v2 y payload original. La fila es la fuente persistente del envío pendiente. |
| `eventos`, `nodos`, `invalidos` | Transiciones de proceso, estado de la conexión MQTT y validación del receptor. |
| `thingspeak_entregas` | Clave `(canal,telemetria_id)`, estado y `entry_id` remoto. La falta de fila indica pendiente si la muestra tiene hora válida. Las confirmaciones se escriben en una transacción. |

| Rúbrica | Entrega de software | Evidencia pendiente |
|---|---|---|
| W1 · 8 | Flask en LAN, API incremental con parámetros y lectura SQLite en modo solo lectura. | Abrir desde otro equipo y ejecutar curl. |
| W2 · 12 | Tabla y gráfica local cada 5 s sin recargar. La API solicita solo IDs nuevos después de la primera carga. | Inspeccionar el tráfico en el navegador e insertar una muestra real. |
| W3 · 5 | Timeout, mensaje de fallo, reintento automático y máximo de 50 filas en el panel. | Detener Flask 15 s y volver a iniciarlo con la página abierta. |
| T1 · 5 | Mapeo de campos y variables sin credenciales en el código. | Configurar el canal real y mostrar sus gráficas. |
| T2 · 10 | Publicador separado, HTTPS, lotes, límites de tiempo y manejo de respuestas. | Verificar respuestas y ritmo contra ThingSpeak real. |
| T3 · 10 | UTC del ESP32, valores originales y verificación por secuencia. | Cotejar muestras reales con la lectura del canal. |
| P1 · 12 | Pendientes en telemetría SQLite y confirmaciones persistentes por canal. | Mostrar conteos de pendientes y confirmados de una prueba real. |
| P2 · 10 | Reintento con backoff y recuperación en lotes ordenados. | Cortar Internet durante 5 min conservando la LAN. |
| P3 · 8 | WAL, transacciones, `synchronous=FULL` y verificación antes de reintentar. | Cortar energía de la Raspberry en un ensayo y verificar la integridad al relanzar. |
| P4 · 5 | El receptor y el dashboard local son independientes de Internet y muestran pendientes. | Mostrar en la LAN el avance de la tabla y la cola durante el corte. |
| I1 · 8 | Verificador de SQLite contra una lectura del canal y exportación CSV de evidencias. | Medir continuidad y puesta al día, con y sin apagado. |
| I2 · 7 | Este procedimiento, arquitectura, esquema y `requirements.txt`. | Relanzar el sistema siguiendo el procedimiento en el equipo final. |

## Prueba de continuidad y evidencia

1. Confirma primero que el ESP32 publica con UTC de origen válido y el panel avanza. Anota la última secuencia. Corta **solo la salida a Internet** del gateway durante cinco minutos y conserva el enlace LAN entre el ESP32 y Mosquitto. La tabla local debe continuar y los pendientes deben crecer.
2. Anota la primera y última `seq` del intervalo de telemetría. Restituye Internet y anota `date +%s` en ese instante. El publicador debe drenar los registros pendientes.
3. En la misma carpeta y con el mismo entorno ejecuta el siguiente comando sustituyendo los tres valores de ejemplo. Repite mientras queden diferencias. El verificador lee el canal por HTTPS, genera `evidencia_thingspeak.csv` y compara la hora y valores de cada fila seleccionada. El tiempo que informa es un límite superior observado en el momento de ejecutar la consulta.

   ```bash
   .venv/bin/python verificar_integracion.py 1000 1149 --restaurado-epoch 1796746193
   ```

4. Repite con un corte de alimentación del gateway durante el período con pendientes, usando una copia de respaldo. Tras arrancar, ejecuta `sqlite3 tostadora.db 'PRAGMA integrity_check;'`, relanza los procesos y compara el intervalo. Rastrea diferencias entre captura ESP32, recepción local y publicación en ThingSpeak por separado.
5. Registra únicamente observaciones reales.

   | Ensayo | UTC inicio / fin | SQLite | ThingSpeak coincidentes | Puesta al día (s) | Integrity check |
   |---|---|---|---|---|---|
   | Corte Internet, LAN activa | pendiente | pendiente | pendiente | pendiente | pendiente |
   | Apagado del gateway con cola | pendiente | pendiente | pendiente | pendiente | pendiente |

Las pruebas de escritorio usan `.venv/bin/python -m unittest -v test_gateway`. Incluyen base temporal, paginación, validación v1 y duplicados, salida abrupta de un proceso y recuperación simulada de 150 publicaciones tras perder la respuesta HTTP. No sustituyen una publicación real ni un corte físico de alimentación. El ACK del ESP32 se recibe desde el broker. SQLite y ThingSpeak se verifican con sus respectivas consultas.
