# Instalación y operación del gateway

[Arquitectura del sistema](../../arquitectura/README.md)

## Arranque manual en Garuda o Raspberry Pi

En una clonación nueva, el código del gateway se encuentra en `codigo/gateway/`. Para actualizar una instalación previa, el procedimiento se ejecuta sobre el directorio que ya utilizan sus servicios.

1. Detener los procesos anteriores del dashboard y del receptor. Respaldar la aplicación y la base de datos. Para SQLite se puede usar `sqlite3 tostadora.db ".backup tostadora-respaldo.db"`. Copiar los archivos de la entrega, incluidos `templates/` y `static/`. Conservar `tostadora.db`, la configuración del broker y las credenciales privadas. El receptor agrega tablas e índices con `IF NOT EXISTS` y conserva las filas v1/v2.
2. En el directorio de instalación, ejecutar `python3 -m venv .venv` y `.venv/bin/python -m pip install -r requirements.txt`. También se puede reutilizar un entorno válido.
3. Si no existe `.env`, crearlo con `(umask 077; cp -n .env.example .env)`. Configurar las variables del broker y, para ThingSpeak, el ID y la Write API Key del canal. Los canales privados requieren también la Read API Key. Usar los mismos valores de `DEVICE_ID`, `THINGSPEAK_CHANNEL_ID` y `TOSTADORA_DB` en todas las terminales. `.env` se excluye del repositorio. En Bash, cargar las variables con `set -a; . ./.env; set +a`. Los valores con espacios o caracteres de shell necesitan comillas.
4. Iniciar el broker existente. Si está instalado como servicio, ejecutar `sudo systemctl start mosquitto`. Para la configuración de prueba en Garuda, ejecutar `mosquitto -c "$PWD/mosquitto-prueba.conf" -v`. El receptor usa un identificador de sesión estable y ACK manual. La recuperación de sesiones del broker tras un reinicio requiere persistencia habilitada y un directorio de datos con permisos de escritura.
5. Iniciar cada proceso en su propia terminal, desde el mismo directorio y con las variables del paso 3 cargadas.

   | Orden | Comando | Comprobación |
   |---|---|---|
   | 1 | `.venv/bin/python subscriber.py` | «Base de datos lista» y nuevas líneas `[TELEM]`. |
   | 2 | `.venv/bin/python app.py` | Acceso desde otro equipo de la LAN a `http://IP_DEL_GATEWAY:5000`. El puerto TCP 5000 queda limitado a la red de ensayo. |
   | 3 | `.venv/bin/python thingspeak_publisher.py` | Muestra el tamaño de los lotes aceptados y, al leerlos de vuelta, las confirmaciones. |

   El receptor y el dashboard pueden arrancar sin Internet. El dashboard funciona como monitor de solo lectura en la LAN. El endpoint incremental se comprueba con `curl -fsS 'http://IP_DEL_GATEWAY:5000/api/datos?desde_id=0'`. La siguiente solicitud utiliza `siguiente_id` de la respuesta anterior. SQLite tiene un timeout de 1 s. La API devuelve HTTP 503 si la base está temporalmente indisponible.

## Configuración del canal ThingSpeak

Utilizar un canal dedicado al dispositivo y activar los ocho campos con sus etiquetas y unidades. La Write API Key permanece en el gateway.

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

## Esquema de almacenamiento

| Tabla | Clave y función |
|---|---|
| `telemetria` | `id` interno creciente para la API, `(device_id,seq)` único para la identidad MQTT, UTC de origen y recepción, columnas v1/v2 y payload original. La fila es la fuente persistente del envío pendiente. |
| `eventos`, `nodos`, `invalidos` | Transiciones de proceso, estado de la conexión MQTT y validación del receptor. |
| `thingspeak_entregas` | Clave `(canal,telemetria_id)`, estado y `entry_id` remoto. La falta de fila indica pendiente si la muestra tiene hora válida. Las confirmaciones se escriben en una transacción. |

## Herramientas de diagnóstico

- `.venv/bin/python -m unittest -v test_gateway` ejecuta las pruebas automatizadas con una base temporal y un canal simulado.
- `.venv/bin/python verificar_integracion.py --help` describe cómo comparar un intervalo de secuencias de SQLite con el canal de ThingSpeak.
