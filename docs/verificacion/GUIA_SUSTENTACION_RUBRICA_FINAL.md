# Guía de sustentación · Tostadora IoT

La guía documenta el procedimiento y las evidencias de los 12 criterios de la rúbrica final. Los ensayos de continuidad abarcan desde SQLite hasta ThingSpeak.

## Preparación

- **Windows.** Abrir el dashboard local (`http://IP_RASPBERRY:5000/`) y ThingSpeak en pestañas separadas. ESP-IDF Monitor permite comprobar el origen de la hora.
- **Raspberry.** Ejecutar los comandos en una sesión SSH iniciada con `ssh USUARIO@IP_RASPBERRY` desde Windows o Garuda. Usar `hostname` para confirmar el equipo. Si cambia la dirección IP, consultar `hostname -I` y actualizar las URL.
- **ThingSpeak.** Verificar que el evaluador tenga acceso a las gráficas. Para canales privados, abrir **Private View** con una cuenta autorizada. Mantener las claves en `.env`, fuera de la evidencia.
- **ESP32.** Mantener el equipo encendido, conectado a la LAN y con hora válida del DS3231. Para la prueba de la gráfica se requiere un sensor con lecturas válidas. El calentador debe permanecer apagado durante el ensayo de variación de temperatura.

Ejecutar el siguiente bloque en la Raspberry al iniciar la sesión SSH y tras reconectar. Si la base de datos no está en `tostadora.db`, ajustar `DB` a su ubicación.

```bash
cd ~/Emb_2_entrega/raspberry_mqtt_v2_actualizado
export DB="$PWD/tostadora.db"
mkdir -p evidencia
systemctl is-active mosquitto tostadora-receptor tostadora-dashboard tostadora-thingspeak
sqlite3 -readonly -header -column "$DB" "
  SELECT seq, datetime(ts_origen,'unixepoch') AS origen_utc,
         ts_fuente, CASE WHEN tc_ok=1 THEN temp_c END AS camara_c
  FROM telemetria WHERE device_id='tostadora-01'
  ORDER BY ts_origen DESC LIMIT 5;"
```

Comprobar que avanzan las secuencias y las horas de origen. `ts_fuente=rtc` identifica el DS3231. `ts_origen` es la hora de adquisición y `ts_recepcion` es la hora en que la Raspberry recibió la muestra. Para los conteos, utilizar UTC y registrar la primera y última secuencia de cada ensayo.

## W1 · Servidor web y API de datos · 8 puntos

**Evidencia pedida.** Abrir el dashboard desde otro equipo de la LAN, llamar al endpoint con `curl` y mostrar la consulta del código.

1. **Windows.** Abrir el dashboard y ejecutar una primera consulta de la API en PowerShell. Después de unos segundos, usar el `siguiente_id` de la primera respuesta como `desde_id` en la segunda consulta.

   ```powershell
   curl.exe -fsS "http://IP_RASPBERRY:5000/api/datos?desde_id=0"
   curl.exe -fsS "http://IP_RASPBERRY:5000/api/datos?desde_id=REEMPLAZA_POR_EL_SIGUIENTE_ID"
   ```

2. **VS Code.** En `raspberry_mqtt_v2_actualizado/app.py`, identificar `get_db()`, que abre SQLite con `mode=ro` y un timeout de 1 s. En `api_datos()`, identificar los parámetros `device_id=?` e `id>?` y los valores que se pasan por separado. El manejador de errores devuelve HTTP 503 si SQLite está temporalmente indisponible.
3. **Raspberry.** Comprobar WAL y ejecutar la prueba de escritorio que cubre la indisponibilidad de la base y las consultas incrementales. El aviso de base indisponible forma parte de esa prueba.

   ```bash
   cd ~/Emb_2_entrega/raspberry_mqtt_v2_actualizado &&
     hostname &&
     pwd &&
     test -f test_gateway.py &&
     sqlite3 -readonly -header -column tostadora.db 'PRAGMA journal_mode;' &&
     .venv/bin/python -m unittest -v test_gateway.GatewayTests.test_api_closed_open_and_incremental
   ```

   La salida debe identificar la Raspberry y la carpeta `Emb_2_entrega/raspberry_mqtt_v2_actualizado` dentro del directorio del usuario SSH. Si una consulta en Garuda devuelve `delete`, el resultado corresponde a la base abierta en ese equipo. Desde otra carpeta, Python puede devolver `No module named 'test_gateway'`.

**Evidencia.** Captura del dashboard abierto desde Windows, salida de las dos consultas y resultado `wal`.

## W2 · Tabla y gráfica cada 5 segundos · 12 puntos

**Evidencia pedida.** Mostrar peticiones cada 5 s en DevTools y una fila nueva que aparezca en la tabla y en la gráfica dentro del siguiente ciclo.

1. **Windows.** Abrir el dashboard y entrar a **F12 → Red**. Activar **Conservar registro**, filtrar por `api/datos` y mantener la pestaña visible. Registrar al menos tres peticiones, el cambio de `desde_id` y los ID nuevos en **Respuesta**.
2. **ESP32.** Generar una muestra real. Con el calentador apagado, sostener unos segundos la punta de la termocupla con la mano. Para demostrar la serie ambiental, comprobar que el sensor entregue datos válidos.
3. **Windows.** Identificar la nueva `seq`, la hora de su fila, el punto en la gráfica y el indicador de última actualización. Medir el tiempo entre la disponibilidad de la fila en la API y su aparición en pantalla. El sondeo ocurre cada 5 s y la adquisición del sensor tiene su propia cadencia.

**Evidencia.** Video o capturas de la pestaña Red, la tabla y la gráfica. En `static/dashboard.js`, `actualizar()` y `setInterval(actualizar, 5000)` implementan el sondeo.

## W3 · Robustez de la interfaz · 5 puntos

**Evidencia pedida.** Detener el servidor web 15 s y relanzarlo con la página abierta.

1. **Windows.** Mantener abiertos el dashboard y **F12 → Consola**.
2. **Raspberry.** Detener únicamente el servicio web y volver a iniciarlo.

   ```bash
   sudo -v
   sudo systemctl stop tostadora-dashboard
   sleep 15
   sudo systemctl start tostadora-dashboard
   systemctl is-active tostadora-dashboard tostadora-receptor
   ```

3. **Windows.** Durante el corte debe aparecer **«Sin conexión con el servidor o la base. Reintentando…»**. Al volver Flask, debe aparecer **«Servidor disponible»** y las filas deben volver a avanzar sin recargar. Con datos suficientes, comprobar el límite de 50 filas. DevTools puede registrar peticiones fallidas durante el corte. Comprobar que JavaScript siga ejecutándose sin excepciones sin manejar.

**Evidencia.** Capturas de la página durante el corte y después, junto con las dos líneas `active`.

## T1 · Configuración del canal ThingSpeak · 5 puntos

**Evidencia pedida.** Mostrar el canal en vivo, la configuración y que la Write API Key queda fuera del repositorio.

1. **ThingSpeak.** Verificar el orden de los campos en **Channel Settings** y presentar las gráficas en **Private View** o en la vista habilitada para el evaluador.

   | Campo | Etiqueta y unidad |
   |---|---|
   | 1 | Temperatura de cámara (°C) |
   | 2 | Temperatura ambiente (°C) |
   | 3 | Humedad relativa (%) |
   | 4 | Presión atmosférica (hPa) |
   | 5 | PWM calefactor (%) |
   | 6 | PWM soplador (%) |
   | 7 | Potencia estimada (W) |
   | 8 | Tiempo transcurrido (s) |

2. **Raspberry.** Mostrar las variables con los valores de las claves ocultos.

   ```bash
   grep -E '^THINGSPEAK_(CHANNEL_ID|WRITE_KEY|READ_KEY)=' .env |
     sed -E 's/^(THINGSPEAK_(WRITE|READ)_KEY)=.*/\1=[oculta]/'
   stat -c 'Permisos %a · %n' .env
   ```

3. **VS Code.** Mostrar el ejemplo de configuración y las reglas de exclusión. Ejecutar estos comandos desde la raíz del checkout que contiene `.git`.

   ```text
   git check-ignore -v raspberry_mqtt_v2_actualizado/.env
   git ls-files -- raspberry_mqtt_v2_actualizado/.env raspberry_mqtt_v2_actualizado/.env.example
   git grep -n "THINGSPEAK_WRITE_KEY" -- raspberry_mqtt_v2_actualizado
   ```

   `.env.example` debe aparecer entre los archivos versionados. En `thingspeak_publisher.py`, `os.getenv("THINGSPEAK_WRITE_KEY")` carga la clave desde el entorno. La comprobación de un valor de credencial debe realizarse en privado.

**Evidencia.** Captura de las gráficas y salida de configuración con las claves ocultas.

## T2 · Cliente de publicación · 10 puntos

**Evidencia pedida.** Mostrar el log de respuestas del publicador y demostrar que, sin Internet, MQTT y SQLite siguen funcionando.

1. **Raspberry, terminal SSH 1.** Consultar el registro del publicador y localizar `Lote aceptado (... tramas), pendiente de cotejo remoto` y `Confirmadas por lectura: ...`. Con registros pendientes, las horas de dos lotes consecutivos permiten comprobar el intervalo mínimo de 15 s.

   ```bash
   journalctl -u tostadora-thingspeak -n 30 --no-pager -o short-iso
   journalctl -u tostadora-thingspeak -f -o short-iso
   ```

2. **Raspberry, terminal SSH 2.** Consultar el registro del receptor. Durante P2, mantener ambas terminales visibles. El publicador debe registrar el error de conectividad y `Reintento en ... s`. El receptor debe seguir registrando `[TELEM]`.

   ```bash
   journalctl -u tostadora-receptor -f -o short-iso
   ```

3. **VS Code y Raspberry.** En `thingspeak_publisher.py`, revisar `ThingSpeak.request()` y `send()` para HTTPS, timeout y manejo de HTTP 200/202, rechazo con valor 0, HTTP 401 y 429. El registro resume los éxitos como lote aceptado o confirmación por lectura. La prueba de escritorio permite mostrar las respuestas específicas.

   ```bash
   .venv/bin/python -m unittest -v test_gateway.GatewayTests.test_thing_speak_responses
   systemctl show -p Id,MainPID tostadora-receptor tostadora-thingspeak
   ```

**Evidencia.** Registros con hora, resultado de la prueba de escritorio y dos PID distintos. **Ctrl+C** cierra cada vista en vivo.

## T3 · Fidelidad de los datos publicados · 10 puntos

**Evidencia pedida.** Comparar cinco registros al azar con un `SELECT` en SQLite y el CSV exportado del canal.

1. **Raspberry.** Cargar la configuración y seleccionar al azar cinco registros confirmados de la última hora con al menos una medición válida de temperatura o ambiente. Si hay menos de cinco, conectar un sensor, comprobar su lectura y esperar a que se publiquen suficientes muestras.

   ```bash
   set -a
   . ./.env
   set +a
   sqlite3 -readonly -header -csv "$DB" "
     SELECT t.device_id || ':' || t.seq AS status,
            strftime('%Y-%m-%dT%H:%M:%SZ',t.ts_origen,'unixepoch') AS created_at,
            CASE WHEN t.tc_ok=1 THEN t.temp_c END AS field1,
            t.temp_amb_c AS field2, t.humedad_pct AS field3,
            t.presion_hpa AS field4, t.pwm_ptc AS field5, t.pwm_blw AS field6,
            t.pot_est_w AS field7, t.t_trans_s AS field8, e.entry_id
     FROM telemetria t
     JOIN thingspeak_entregas e ON e.telemetria_id=t.id
     WHERE t.device_id='tostadora-01' AND e.canal=$THINGSPEAK_CHANNEL_ID
       AND e.estado='confirmado' AND t.ts_origen>=unixepoch()-3600
       AND ((t.tc_ok=1 AND t.temp_c IS NOT NULL) OR t.temp_amb_c IS NOT NULL)
     ORDER BY random() LIMIT 5;" | tee evidencia/T3_sqlite_5_muestras.csv
   ```

2. **ThingSpeak.** En **Data Import / Export**, seleccionar UTC y descargar el CSV. Localizar las cinco identidades `tostadora-01:SEQ` de la columna `status`.
3. **Windows.** Comparar los dos CSV. Para cada identidad debe existir una sola fila en el canal. `created_at` debe coincidir con el UTC de origen, al igual que los valores de `field1` a `field8` cuando estén disponibles. Las celdas vacías representan mediciones ausentes. La publicación por lotes conserva los valores individuales.

**Evidencia.** Ambos CSV. El archivo de ThingSpeak puede mostrar un formato de fecha distinto para el mismo UTC. [Exportación CSV de ThingSpeak](https://www.mathworks.com/help/thingspeak/channel-data-import.html)

## P1 · Registro persistente de pendientes · 12 puntos

**Evidencia pedida.** Mostrar la tabla de control y la línea que la actualiza tras el cotejo remoto.

1. **Raspberry.** Cargar `.env` según T3 y ejecutar la consulta antes, durante y después de P2. Presentar también el esquema de la tabla.

   ```bash
   sqlite3 -readonly "$DB" '.schema thingspeak_entregas'
   sqlite3 -readonly -header -column "$DB" "
     SELECT CASE
              WHEN e.estado IS NOT NULL THEN e.estado
              WHEN t.ts_origen BETWEEN 1704067200 AND 4102444799
                AND t.ts_fuente IN ('rtc','sntp') THEN 'pendiente'
              ELSE 'sin_hora_valida'
            END AS estado_nube, count(*) AS filas
     FROM telemetria t LEFT JOIN thingspeak_entregas e
       ON e.canal=$THINGSPEAK_CHANNEL_ID AND e.telemetria_id=t.id
     WHERE t.device_id='tostadora-01'
     GROUP BY estado_nube;"
   ```

2. **VS Code.** Revisar `pending()` y `cycle()` en `thingspeak_publisher.py`. En `cycle()`, identificar la comparación de `status` y valores, la decisión `confirmado` con `entry_id` y el `INSERT INTO thingspeak_entregas` dentro de la transacción. El registro con hora válida permanece pendiente hasta que se crea la entrada de control. Los conflictos y las filas sin hora válida se contabilizan por separado.

**Evidencia.** Conteos antes, durante y después del corte, junto con una captura del código. El PUBACK acredita recepción por Mosquitto. El `entry_id` cotejado acredita la entrega en ThingSpeak.

## P2 · Recuperación tras perder Internet · 10 puntos

**Evidencia pedida.** Cortar solo Internet durante **5 minutos**, mantener la LAN y demostrar la recuperación automática.

1. **Raspberry.** Esperar a que se vacíe la cola previa, comprobar la hora del ESP32 y abrir los dos registros de T2.
2. **Router o punto de acceso.** Cortar el enlace WAN manteniendo la LAN activa. Si se utiliza un punto de acceso móvil, verificar antes que desactivar los datos móviles conserve la comunicación local. Mantener Mosquitto, el ESP32 y Flask activos.
3. **Raspberry.** Registrar el comienzo del corte y comprobar durante los 5 minutos que falla el acceso externo mientras el dashboard local responde.

   ```bash
   date +%s > evidencia/P2_inicio_epoch.txt
   date -u
   curl -sS --max-time 5 -o /dev/null -w 'ThingSpeak HTTP %{http_code}\n' https://api.thingspeak.com/
   curl -fsS --max-time 5 'http://127.0.0.1:5000/api/datos?desde_id=0' >/dev/null &&
     printf 'API local disponible\n'
   ```

4. Restablecer Internet a los 300 s y registrar la hora. Comprobar que el publicador vuelve a aceptar y confirmar lotes tras el intervalo de reintento, sin reiniciar el proceso. Conservar los dos registros del intervalo.

   ```bash
   date +%s > evidencia/P2_restaurado_epoch.txt
   INICIO=$(cat evidencia/P2_inicio_epoch.txt)
   FIN=$(cat evidencia/P2_restaurado_epoch.txt)
   echo "Duración observada: $((FIN - INICIO)) s"
   journalctl -u tostadora-thingspeak --since "@$INICIO" -o short-iso --no-pager |
     tee evidencia/P2_publicador.log
   journalctl -u tostadora-receptor --since "@$INICIO" -o short-iso --no-pager |
     tee evidencia/P2_receptor.log
   ```

5. **VS Code.** En `thingspeak_publisher.py`, identificar `BATCH_LIMIT = 960`, `INTERVAL_S = 15`, `ORDER BY t.ts_origen, t.seq` y la construcción de `created_at` a partir de `ts_origen`. Aplicar el conteo de I1.

**Evidencia.** Hora de inicio y restauración, registros de reintento y confirmación, duración y CSV de I1.

## P3 · Recuperación tras apagar la Raspberry · 8 puntos

**Evidencia pedida.** Cortar físicamente la alimentación de la Raspberry con pendientes, relanzar según la documentación y probar integridad y continuidad.

1. **Raspberry.** Realizar un respaldo consistente antes de iniciar un ensayo independiente, con Internet interrumpido y la LAN activa según P2.

   ```bash
   sqlite3 "$DB" ".backup evidencia/tostadora-antes-P3.db"
   date +%s > evidencia/P3_inicio_epoch.txt
   ```

2. Esperar a que se acumulen pendientes y cargar `.env` en la Raspberry según T3. Ejecutar el bloque inmediatamente antes del corte de alimentación. Conservar `P3_antes.csv` fuera de la Raspberry o registrar la salida de `tee`.

   ```bash
   INICIO=$(cat evidencia/P3_inicio_epoch.txt)
   date +%s > evidencia/P3_ultimo_epoch_antes_del_corte.txt
   FIN=$(cat evidencia/P3_ultimo_epoch_antes_del_corte.txt)
   sqlite3 -readonly -header -csv "$DB" "
     SELECT t.seq, t.ts_origen, t.ts_fuente
     FROM telemetria t LEFT JOIN thingspeak_entregas e
       ON e.telemetria_id=t.id AND e.canal=$THINGSPEAK_CHANNEL_ID
     WHERE t.device_id='tostadora-01'
       AND t.ts_origen >= $INICIO AND t.ts_origen < $FIN
       AND t.ts_fuente='rtc' AND e.telemetria_id IS NULL
     ORDER BY t.seq;" | tee evidencia/P3_antes.csv
   ```

3. Mantener el ESP32 alimentado por separado. Cortar físicamente la alimentación de la Raspberry y volver a conectarla con Internet aún interrumpido. Para documentar el estado de la sincronización horaria, registrar las salidas de `date -u` y `timedatectl show -p NTPSynchronized` al iniciar sesión.
4. **Raspberry, después del arranque.** Volver a ejecutar el bloque de preparación y comprobar integridad y WAL. Los servicios instalados arrancan automáticamente. Para la demostración del relanzamiento manual, aplicar I2.

   ```bash
   sqlite3 -readonly "$DB" 'PRAGMA integrity_check; PRAGMA journal_mode;'
   systemctl is-active mosquitto tostadora-receptor tostadora-dashboard tostadora-thingspeak
   ```

5. Restituir Internet, registrar la hora con `date +%s > evidencia/P3_restaurado_epoch.txt` y esperar las confirmaciones. Aplicar I1 al intervalo delimitado por la primera y la última `seq` de `P3_antes.csv`. Los registros identificados antes del corte deben conservar su hora de origen. Si el intervalo incluye otras filas, informar por separado las identidades del CSV original.
6. **VS Code.** Identificar `PRAGMA synchronous=FULL` y la transacción de confirmaciones en `thingspeak_publisher.py`, así como WAL y las claves de unicidad en `schema.sql`.

**Evidencia.** Respaldo, lista anterior al apagado, registro del corte físico, salida `ok` y `wal`, y cotejo posterior de las mismas filas.

## P4 · Operación local sin Internet · 5 puntos

**Evidencia pedida.** Mostrar la tabla actualizándose cada 5 s y el número de pendientes mientras la Raspberry sigue aislada de Internet.

1. **Windows.** Mantener abierto el dashboard con **F12 → Red** durante los cinco minutos de P2. Registrar dos secuencias distintas del intervalo y el incremento del contador **pendientes de publicar**.
2. **Raspberry.** Ejecutar la consulta P1 al comienzo y al final del corte. Mostrar también las últimas filas almacenadas.

   ```bash
   sqlite3 -readonly -header -column "$DB" "
     SELECT seq, datetime(ts_origen,'unixepoch') AS origen_utc, ts_fuente
     FROM telemetria WHERE device_id='tostadora-01'
     ORDER BY id DESC LIMIT 5;"
   ```

**Evidencia.** Captura o video de la actualización local y el contador, junto con la falla de acceso a ThingSpeak comprobada en P2.

## I1 · Continuidad extremo a extremo · 8 puntos

**Evidencia pedida.** Mostrar una tabla de resultados y un conteo en vivo de SQLite contra el canal, con tiempo de recuperación, para P2 y P3.

1. **Raspberry, ensayo P2.** Obtener el conteo y las secuencias con hora de origen dentro del intervalo. Una cadencia de 2 s durante 300 s produce cerca de 150 muestras. Registrar el conteo observado y las diferencias.

   ```bash
   INICIO=$(cat evidencia/P2_inicio_epoch.txt)
   FIN=$(cat evidencia/P2_restaurado_epoch.txt)
   sqlite3 -readonly -header -column "$DB" "
     SELECT COUNT(*) AS sqlite, MIN(seq) AS primera_seq, MAX(seq) AS ultima_seq
     FROM telemetria
     WHERE device_id='tostadora-01' AND ts_fuente='rtc'
       AND ts_origen >= $INICIO AND ts_origen < $FIN;"
   ```

2. Cargar `.env` según T3. Sustituir los dos marcadores en mayúsculas por las secuencias obtenidas y ejecutar el verificador. Este consulta el canal y guarda coincidencias por identidad, fecha y valores. Repetir el cotejo hasta que coincidan los conteos o documentar los faltantes.

   ```bash
   .venv/bin/python verificar_integracion.py PRIMERA_SEQ ULTIMA_SEQ \
     --restaurado-epoch "$(cat evidencia/P2_restaurado_epoch.txt)" \
     --csv evidencia/I1_corte_internet.csv
   ```

3. **Raspberry, ensayo P3.** Repetir con las secuencias de `P3_antes.csv` y la hora de restitución de su conexión. Si el reloj de la Raspberry estaba desajustado al restaurar Internet, registrar el epoch desde una referencia UTC confiable. El bloque toma la primera y la última secuencia del CSV para el cotejo.

   ```bash
   if [ "$(wc -l < evidencia/P3_antes.csv)" -gt 1 ]; then
     PRIMERA_SEQ=$(awk -F, 'NR==2 {print $1; exit}' evidencia/P3_antes.csv)
     ULTIMA_SEQ=$(awk -F, 'END {print $1}' evidencia/P3_antes.csv)
     .venv/bin/python verificar_integracion.py "$PRIMERA_SEQ" "$ULTIMA_SEQ" \
       --restaurado-epoch "$(cat evidencia/P3_restaurado_epoch.txt)" \
       --csv evidencia/I1_apagado_raspberry.csv
   else
     printf 'Ensayo P3 sin filas previas pendientes\n'
   fi
   ```

4. Comparar los conjuntos de ambos ensayos. El verificador toma todas las filas SQLite entre ambas secuencias. Si el conteo incluye filas fuera del intervalo o de la lista previa a P3, cotejar únicamente las identidades esperadas en el CSV. El siguiente bloque compara las filas de P3 por secuencia y hora de origen.

   ```bash
   .venv/bin/python - <<'PY'
   import csv
   from datetime import datetime, timezone

   def leer(ruta):
       with open(ruta, encoding="utf-8", newline="") as archivo:
           return list(csv.DictReader(archivo))

   esperadas = {
       (fila["seq"], datetime.fromtimestamp(int(fila["ts_origen"]), timezone.utc)
        .strftime("%Y-%m-%dT%H:%M:%SZ"))
       for fila in leer("evidencia/P3_antes.csv")
   }
   confirmadas = {
       (fila["seq"], fila["hora_origen_utc"])
       for fila in leer("evidencia/I1_apagado_raspberry.csv")
       if fila["resultado"] == "coincide"
   }
   print("Antes:", len(esperadas), "Coincidencias:", len(esperadas & confirmadas))
   print("Faltantes (seq, UTC):", sorted(esperadas - confirmadas))
   raise SystemExit(0 if esperadas and esperadas <= confirmadas else 1)
   PY
   ```

   Un intervalo vacío, una muestra sin hora o una identidad faltante se anota como tal. El tiempo de puesta al día impreso es un **límite superior observado** al momento de la consulta.
5. **Sustentación.** Ejecutar `SELECT COUNT(*)` y el verificador ante el evaluador. Presentar los dos CSV y registrar los resultados medidos en la tabla.

   | Ensayo | Inicio y restauración UTC | Primera y última seq | SQLite esperado | Coincidencias ThingSpeak | Faltantes o duplicados | Puesta al día (s) | Integridad |
   |---|---|---|---:|---:|---|---:|---|
   | P2 · 5 min sin Internet | Por medir | Por medir | — | — | — | — | — |
   | P3 · Apagado de la Raspberry | Por medir | Por medir | — | — | — | — | — |

## I2 · Documentación y procedimiento de arranque · 7 puntos

**Evidencia pedida.** Que el evaluador relance el sistema con la documentación después de P3.

1. **VS Code.** Presentar el diagrama ESP32 → Mosquitto → SQLite → dashboard y ThingSpeak en `raspberry_mqtt_v2_actualizado/RUBRICA_FINAL.md`, junto con `requirements.txt` y `schema.sql`.
2. **Raspberry.** El evaluador puede aplicar la secuencia de arranque. Si los servicios de aplicación ya están activos tras P3, detenerlos con `sudo systemctl stop tostadora-thingspeak tostadora-dashboard tostadora-receptor` antes del relanzamiento. Mantener una sola instancia por servicio.

   ```bash
   sudo systemctl start mosquitto
   sudo systemctl start tostadora-receptor
   sudo systemctl start tostadora-dashboard
   sudo systemctl start tostadora-thingspeak
   systemctl is-active mosquitto tostadora-receptor tostadora-dashboard tostadora-thingspeak
   journalctl -u tostadora-receptor -n 8 --no-pager
   journalctl -u tostadora-thingspeak -n 8 --no-pager
   ```

3. **Windows.** El evaluador abre el dashboard desde la LAN. En la Raspberry se comprueba la recepción de líneas `[TELEM]` y, cuando haya pendientes, su confirmación por el publicador. El procedimiento de instalación desde cero figura en la [guía del repositorio](../../raspberry_mqtt_v2_actualizado/RUBRICA_FINAL.md).

**Evidencia.** Captura de los cuatro servicios activos y acceso al dashboard desde el equipo de sustentación.
