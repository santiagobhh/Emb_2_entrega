# Guía de sustentación · Tostadora IoT

Cada apartado indica qué pide la columna **«Evidencia verificable en sustentación»**, dónde hacer la prueba y qué conservar. La guía cubre los 12 criterios de la rúbrica final. Los ensayos de continuidad se verifican desde SQLite hasta ThingSpeak.

## Preparación

- **Windows.** Abre el dashboard local (`http://IP_RASPBERRY:5000/`) en el navegador y conserva VS Code con ESP-IDF Monitor si quieres mostrar el origen de la hora. Abre otra pestaña para ThingSpeak.
- **Raspberry.** Ejecuta los comandos marcados para la Raspberry dentro de la sesión SSH. Desde Windows o Garuda, usa `ssh USUARIO@IP_RASPBERRY`. Confirma con `hostname` que entraste a la Raspberry antes de ejecutar las pruebas. Si cambió la IP, consulta `hostname -I` en la Raspberry y actualiza las URL de la demostración.
- **ThingSpeak.** Ten abierto tu canal y verifica que el evaluador pueda ver las gráficas. Para un canal privado, muestra **Private View** desde tu cuenta. Mantén las claves en `.env` y fuera de los archivos de evidencia.
- **ESP32.** Déjalo encendido, en la LAN y con la hora válida del DS3231. Usa un sensor conectado para la demostración de la gráfica. Deja el calentador apagado para el ensayo de variación de temperatura.

En la Raspberry, ejecuta este bloque al empezar y después de reconectar por SSH. Los comandos de la guía usan la base `tostadora.db` de esta instalación. Si cambiaste su ubicación, ajusta `DB`.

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

Espera a que las secuencias y las horas de origen avancen. `ts_fuente=rtc` identifica el DS3231. `ts_origen` es la hora de adquisición y `ts_recepcion` es la hora en que la Raspberry recibió la muestra. Para los conteos, usa UTC y conserva la primera y última secuencia de cada ensayo.

## W1 · Servidor web y API de datos · 8 puntos

**Evidencia pedida.** Abrir el dashboard desde otro equipo de la LAN, llamar al endpoint con `curl` y mostrar la consulta del código.

1. **Windows.** Abre el dashboard y muestra en PowerShell una primera consulta de la API. Copia el número de `siguiente_id`, espera unos segundos y úsalo como `desde_id` en la segunda.

   ```powershell
   curl.exe -fsS "http://IP_RASPBERRY:5000/api/datos?desde_id=0"
   curl.exe -fsS "http://IP_RASPBERRY:5000/api/datos?desde_id=REEMPLAZA_POR_EL_SIGUIENTE_ID"
   ```

2. **VS Code.** Abre `raspberry_mqtt_v2_actualizado/app.py`. Muestra `get_db()`, que abre SQLite con `mode=ro` y timeout de 1 s. En `api_datos()`, enseña los parámetros `device_id=?` e `id>?` y los valores que se pasan por separado. Muestra también el manejador que devuelve HTTP 503 si SQLite está temporalmente indisponible.
3. **Raspberry.** Comprueba WAL y ejecuta la prueba de escritorio que cubre base indisponible e incrementos. El aviso por base indisponible es esperado en esa prueba.

   ```bash
   cd ~/Emb_2_entrega/raspberry_mqtt_v2_actualizado &&
     hostname &&
     pwd &&
     test -f test_gateway.py &&
     sqlite3 -readonly -header -column tostadora.db 'PRAGMA journal_mode;' &&
     .venv/bin/python -m unittest -v test_gateway.GatewayTests.test_api_closed_open_and_incremental
   ```

   La salida debe mostrar el nombre de tu Raspberry y la ruta de `Emb_2_entrega/raspberry_mqtt_v2_actualizado` dentro de tu carpeta de usuario. Si una consulta ejecutada desde Garuda muestra `delete`, ese resultado corresponde a la base que abriste allí. El ensayo usa la base de la Raspberry. Desde otra carpeta, Python puede devolver `No module named 'test_gateway'`.

**Guarda** una captura del dashboard abierto desde Windows, las dos consultas y el resultado `wal`.

## W2 · Tabla y gráfica cada 5 segundos · 12 puntos

**Evidencia pedida.** Mostrar peticiones cada 5 s en DevTools y una fila nueva que aparezca en la tabla y en la gráfica dentro del siguiente ciclo.

1. **Windows.** Abre el dashboard, pulsa **F12 → Red**, activa **Conservar registro** y filtra por `api/datos`. Deja la pestaña visible. Observa tres o más peticiones, el cambio de `desde_id` y los ID nuevos en la pestaña **Respuesta** de cada petición.
2. **ESP32.** Genera una muestra real. Con el calentador apagado, sujeta unos segundos la punta de la termocupla con la mano. Si vas a mostrar la serie ambiental, comprueba que el sensor ambiental esté entregando datos válidos.
3. **Windows.** Señala la nueva `seq`, la hora de la fila, el punto correspondiente en la gráfica y el indicador de última actualización. Mide desde que la fila ya está disponible en la API hasta que aparece en pantalla. El periodo de sondeo es 5 s y el sensor tiene su propia cadencia de adquisición.

**Guarda** un video corto o capturas donde se vean Red, tabla y gráfica. En `static/dashboard.js`, `actualizar()` y `setInterval(actualizar, 5000)` son la referencia de código.

## W3 · Robustez de la interfaz · 5 puntos

**Evidencia pedida.** Detener el servidor web 15 s y relanzarlo con la página abierta.

1. **Windows.** Deja el dashboard y **F12 → Consola** abiertos.
2. **Raspberry.** Detén únicamente el servicio web y vuelve a iniciarlo.

   ```bash
   sudo -v
   sudo systemctl stop tostadora-dashboard
   sleep 15
   sudo systemctl start tostadora-dashboard
   systemctl is-active tostadora-dashboard tostadora-receptor
   ```

3. **Windows.** Durante el corte debe aparecer **«Sin conexión con el servidor o la base. Reintentando…»**. Al volver Flask debe aparecer **«Servidor disponible»** y avanzar las filas sin recargar. Con datos suficientes, muestra el límite de 50 filas. DevTools puede registrar peticiones de red fallidas durante el corte. Comprueba que el código JavaScript siga ejecutándose sin excepciones sin manejar.

**Guarda** capturas de la página durante el corte y después, junto con las dos líneas `active`.

## T1 · Configuración del canal ThingSpeak · 5 puntos

**Evidencia pedida.** Mostrar el canal en vivo, la configuración y que la Write API Key queda fuera del repositorio.

1. **ThingSpeak.** Abre **Channel Settings** y comprueba este orden. Luego muestra las gráficas en **Private View** o la vista que habilitaste para el evaluador.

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

2. **Raspberry.** Muestra las variables con las claves ocultas.

   ```bash
   grep -E '^THINGSPEAK_(CHANNEL_ID|WRITE_KEY|READ_KEY)=' .env |
     sed -E 's/^(THINGSPEAK_(WRITE|READ)_KEY)=.*/\1=[oculta]/'
   stat -c 'Permisos %a · %n' .env
   ```

3. **VS Code.** En la copia Git donde tengas `.git`, muestra el ejemplo de configuración y las reglas de exclusión. Estos comandos se ejecutan en **la raíz de esa copia**, fuera de la sesión SSH si el checkout está en Windows.

   ```text
   git check-ignore -v raspberry_mqtt_v2_actualizado/.env
   git ls-files -- raspberry_mqtt_v2_actualizado/.env raspberry_mqtt_v2_actualizado/.env.example
   git grep -n "THINGSPEAK_WRITE_KEY" -- raspberry_mqtt_v2_actualizado
   ```

   Debe aparecer `.env.example` entre los archivos versionados. En el código, muestra `os.getenv("THINGSPEAK_WRITE_KEY")` en `thingspeak_publisher.py`. Si el evaluador pide buscar el valor exacto de la clave, hazlo en privado para preservar la credencial.

**Guarda** la captura de las gráficas y la salida de configuración con las claves ocultas.

## T2 · Cliente de publicación · 10 puntos

**Evidencia pedida.** Mostrar el log de respuestas del publicador y demostrar que, sin Internet, MQTT y SQLite siguen funcionando.

1. **Raspberry, terminal SSH 1.** Abre el log del publicador. Busca `Lote aceptado (... tramas), pendiente de cotejo remoto` y `Confirmadas por lectura: ...`. Usa las horas de dos lotes aceptados consecutivos para mostrar el intervalo de al menos 15 s cuando haya backlog.

   ```bash
   journalctl -u tostadora-thingspeak -n 30 --no-pager -o short-iso
   journalctl -u tostadora-thingspeak -f -o short-iso
   ```

2. **Raspberry, terminal SSH 2.** Abre el log del receptor. Durante P2 deja ambas terminales visibles. El publicador debe mostrar un error de conectividad y `Reintento en ... s`. El receptor debe seguir mostrando `[TELEM]`.

   ```bash
   journalctl -u tostadora-receptor -f -o short-iso
   ```

3. **VS Code y Raspberry.** En `thingspeak_publisher.py`, muestra `ThingSpeak.request()` y `send()` para HTTPS, timeout, manejo de HTTP 200/202, rechazo con valor 0, HTTP 401 y 429. Los éxitos del log se resumen como lote aceptado o confirmación por lectura. Para enseñar las respuestas específicas, ejecuta esta prueba de escritorio y abre su código.

   ```bash
   .venv/bin/python -m unittest -v test_gateway.GatewayTests.test_thing_speak_responses
   systemctl show -p Id,MainPID tostadora-receptor tostadora-thingspeak
   ```

**Guarda** los logs con hora, el resultado de la prueba de escritorio y dos PID distintos. Sal de cada vista en vivo con **Ctrl+C**.

## T3 · Fidelidad de los datos publicados · 10 puntos

**Evidencia pedida.** Comparar cinco registros al azar con un `SELECT` en SQLite y el CSV exportado del canal.

1. **Raspberry.** Carga la configuración para filtrar por tu canal. Elige al azar cinco registros confirmados de la última hora que tengan al menos una medición válida de temperatura o ambiente. Si aparecen menos de cinco, conecta un sensor, verifica su lectura y deja que se publiquen suficientes muestras.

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

2. **ThingSpeak.** En el canal entra a **Data Import / Export**. Selecciona **UTC** en la exportación y pulsa **Download**. Busca en ese CSV las cinco identidades `tostadora-01:SEQ` de la columna `status`.
3. **Windows.** Muestra ambos CSV lado a lado. Para cada identidad, comprueba que existe una sola fila en el CSV del canal, que `created_at` coincide con el UTC de origen y que los valores de `field1` a `field8` coinciden cuando están disponibles. Una celda vacía representa una medición ausente. Explica que el publicador agrupa muestras en lotes para conservar los valores individuales.

**Guarda** los dos CSV. El exportado por ThingSpeak puede mostrar un formato de fecha distinto con el mismo UTC. [Exportación CSV de ThingSpeak](https://www.mathworks.com/help/thingspeak/channel-data-import.html)

## P1 · Registro persistente de pendientes · 12 puntos

**Evidencia pedida.** Mostrar la tabla de control y la línea que la actualiza tras el cotejo remoto.

1. **Raspberry.** Carga `.env` como en T3 y ejecuta esta consulta antes, durante y después de P2. También muestra el esquema de la tabla.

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

2. **VS Code.** En `thingspeak_publisher.py`, muestra `pending()` y `cycle()`. En `cycle()`, señala la comparación de `status` y valores, la decisión `confirmado` con `entry_id` y el `INSERT INTO thingspeak_entregas` dentro de la transacción. El registro con hora válida permanece pendiente mientras no tenga una entrada de control. Un conflicto y una fila sin hora válida se reportan aparte.

**Guarda** los conteos de antes, durante el corte y después del drenaje, junto con la captura del código. Un PUBACK del ESP32 acredita recepción por Mosquitto. El `entry_id` verificado acredita la entrega en ThingSpeak.

## P2 · Recuperación tras perder Internet · 10 puntos

**Evidencia pedida.** Cortar solo Internet durante **5 minutos**, mantener la LAN y demostrar la recuperación automática.

1. **Raspberry.** Antes de empezar, deja que drene la cola anterior, confirma que el reloj del ESP32 está en hora y abre los dos logs de T2.
2. **Router o punto de acceso.** Corta la salida WAN conservando el Wi-Fi/LAN. Si usas un hotspot, confirma antes que puedas desactivar los datos móviles conservando la comunicación local entre los equipos. Mantén Mosquitto, el ESP32 y Flask activos.
3. **Raspberry.** Anota el inicio inmediatamente al cortar. Comprueba durante los 5 minutos que falla el acceso externo mientras el dashboard local responde.

   ```bash
   date +%s > evidencia/P2_inicio_epoch.txt
   date -u
   curl -sS --max-time 5 -o /dev/null -w 'ThingSpeak HTTP %{http_code}\n' https://api.thingspeak.com/
   curl -fsS --max-time 5 'http://127.0.0.1:5000/api/datos?desde_id=0' >/dev/null &&
     printf 'API local disponible\n'
   ```

4. A los 300 s, restablece Internet. Anota el momento de restauración y comprueba que el publicador vuelve a aceptar lotes y confirmarlos **sin reiniciarlo**. El backoff puede demorar el primer reintento. Conserva ambos logs del intervalo.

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

5. **VS Code.** En `thingspeak_publisher.py` muestra `BATCH_LIMIT = 960`, `INTERVAL_S = 15`, `ORDER BY t.ts_origen, t.seq` y la construcción de `created_at` a partir de `ts_origen`. Haz el conteo de I1 para este ensayo.

**Guarda** hora de inicio y de restauración, logs de reintento y confirmación, duración y CSV de I1.

## P3 · Recuperación tras apagar la Raspberry · 8 puntos

**Evidencia pedida.** Cortar físicamente la alimentación de la Raspberry con pendientes, relanzar según la documentación y probar integridad y continuidad.

1. **Raspberry.** Antes del ensayo, haz un respaldo consistente. Usa el tiempo de un ensayo nuevo, con Internet cortado y la LAN activa como en P2.

   ```bash
   sqlite3 "$DB" ".backup evidencia/tostadora-antes-P3.db"
   date +%s > evidencia/P3_inicio_epoch.txt
   ```

2. Deja acumular un grupo de pendientes. En la Raspberry, carga `.env` como en T3. Inmediatamente antes de cortar la alimentación, ejecuta este bloque. Guarda una copia de `P3_antes.csv` fuera de la Raspberry o conserva la salida que imprime `tee`.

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

3. Deja el ESP32 alimentado por separado. Desconecta físicamente la alimentación de la Raspberry durante el ensayo y vuelve a conectarla **manteniendo Internet cortado al inicio**. Si quieres mostrar la condición sin hora de red, registra `date -u` y `timedatectl show -p NTPSynchronized` al entrar. Conserva la condición real observada del reloj de la Raspberry.
4. **Raspberry, después del arranque.** Vuelve a ejecutar el bloque de preparación. Verifica integridad y WAL. Los servicios instalados arrancan automáticamente. Para mostrar el relanzamiento manual, sigue I2 con el evaluador.

   ```bash
   sqlite3 -readonly "$DB" 'PRAGMA integrity_check; PRAGMA journal_mode;'
   systemctl is-active mosquitto tostadora-receptor tostadora-dashboard tostadora-thingspeak
   ```

5. Restituye Internet y anota `date +%s > evidencia/P3_restaurado_epoch.txt`. Espera confirmaciones. Usa como intervalo el primer y último `seq` de `P3_antes.csv` para ejecutar el cotejo de I1. Compara las identidades **exactas** de ese CSV con las coincidencias del verificador. Deben seguir todas y conservar la hora de origen. Si el intervalo contiene otras filas, informa las identidades del CSV original por separado.
6. **VS Code.** Muestra `PRAGMA synchronous=FULL` y la transacción de confirmaciones en `thingspeak_publisher.py`. En `schema.sql` muestra WAL y las claves de unicidad.

**Guarda** respaldo, lista anterior al apagado, evidencia del corte físico, salida `ok` y `wal`, y evidencia de entrega de las mismas filas tras recuperar Internet.

## P4 · Operación local sin Internet · 5 puntos

**Evidencia pedida.** Mostrar la tabla actualizándose cada 5 s y el número de pendientes mientras la Raspberry sigue aislada de Internet.

1. Durante los cinco minutos de P2, **Windows**, deja el dashboard abierto con **F12 → Red**. Señala dos secuencias distintas que aparezcan durante el corte y cómo aumenta **pendientes de publicar**.
2. **Raspberry.** Ejecuta la consulta de P1 al principio y al final del corte. Muestra además las últimas filas guardadas.

   ```bash
   sqlite3 -readonly -header -column "$DB" "
     SELECT seq, datetime(ts_origen,'unixepoch') AS origen_utc, ts_fuente
     FROM telemetria WHERE device_id='tostadora-01'
     ORDER BY id DESC LIMIT 5;"
   ```

**Guarda** una captura o video que muestre la actualización local, el contador y la falla de acceso a ThingSpeak comprobada en P2.

## I1 · Continuidad extremo a extremo · 8 puntos

**Evidencia pedida.** Mostrar una tabla de resultados y un conteo en vivo de SQLite contra el canal, con tiempo de recuperación, para P2 y P3.

1. **Raspberry, ensayo P2.** Obtén el conteo y las secuencias con hora de origen dentro de la ventana del corte. Espera una cantidad cercana a 150 muestras para 300 s a una cadencia de 2 s. Usa el conteo observado y explica cualquier diferencia.

   ```bash
   INICIO=$(cat evidencia/P2_inicio_epoch.txt)
   FIN=$(cat evidencia/P2_restaurado_epoch.txt)
   sqlite3 -readonly -header -column "$DB" "
     SELECT COUNT(*) AS sqlite, MIN(seq) AS primera_seq, MAX(seq) AS ultima_seq
     FROM telemetria
     WHERE device_id='tostadora-01' AND ts_fuente='rtc'
       AND ts_origen >= $INICIO AND ts_origen < $FIN;"
   ```

2. Carga `.env` como en T3. Sustituye los dos valores en mayúscula por las secuencias impresas y ejecuta el verificador. Este consulta el canal y guarda las coincidencias por identidad, fecha y valores. Repite hasta que ambos conteos coincidan o documenta los faltantes.

   ```bash
   .venv/bin/python verificar_integracion.py PRIMERA_SEQ ULTIMA_SEQ \
     --restaurado-epoch "$(cat evidencia/P2_restaurado_epoch.txt)" \
     --csv evidencia/I1_corte_internet.csv
   ```

3. **Raspberry, ensayo P3.** Repite con las secuencias de `P3_antes.csv` y su propia hora de restauración. Si la hora de la Raspberry estaba desajustada al volver Internet, anota la restauración con una referencia UTC confiable y usa ese epoch para calcular el tiempo. La consulta de P3 ya dejó el CSV ordenado por secuencia. Este bloque lee sus extremos y ejecuta el cotejo.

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

4. Para ambos ensayos, coteja las poblaciones. El verificador toma todas las filas SQLite entre ambas secuencias. Si su conteo incluye filas fuera del intervalo temporal o fuera de la lista previa a P3, usa el CSV para comparar solo las identidades esperadas. Este bloque compara automáticamente las filas de P3 por secuencia y por hora de origen.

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
5. **En la sustentación.** Ejecuta el `SELECT COUNT(*)` y el verificador delante del evaluador. Muestra los dos CSV y llena esta tabla con los resultados reales.

   | Ensayo | Inicio y restauración UTC | Primera y última seq | SQLite esperado | Coincidencias ThingSpeak | Faltantes o duplicados | Puesta al día (s) | Integridad |
   |---|---|---|---:|---:|---|---:|---|
   | P2 · 5 min sin Internet | Por medir | Por medir | — | — | — | — | — |
   | P3 · Apagado de la Raspberry | Por medir | Por medir | — | — | — | — | — |

## I2 · Documentación y procedimiento de arranque · 7 puntos

**Evidencia pedida.** Que el evaluador relance el sistema con la documentación después de P3.

1. **VS Code.** Abre `raspberry_mqtt_v2_actualizado/RUBRICA_FINAL.md` y muestra el diagrama **ESP32 → Mosquitto → SQLite → dashboard y ThingSpeak**. Abre también `requirements.txt` y `schema.sql`.
2. **Raspberry.** Dale al evaluador esta secuencia de arranque de servicios para la Raspberry instalada. Si ya están activos tras P3 y quiere observar un relanzamiento, puede usar `sudo systemctl stop tostadora-thingspeak tostadora-dashboard tostadora-receptor` y seguir el bloque en orden. Mantén una sola instancia por servicio.

   ```bash
   sudo systemctl start mosquitto
   sudo systemctl start tostadora-receptor
   sudo systemctl start tostadora-dashboard
   sudo systemctl start tostadora-thingspeak
   systemctl is-active mosquitto tostadora-receptor tostadora-dashboard tostadora-thingspeak
   journalctl -u tostadora-receptor -n 8 --no-pager
   journalctl -u tostadora-thingspeak -n 8 --no-pager
   ```

3. **Windows.** El evaluador abre el dashboard desde la LAN. En la Raspberry comprueba que llegan líneas `[TELEM]`; después muestra las confirmaciones del publicador cuando haya pendientes. Para una instalación desde cero, el orden, las dependencias y el arranque manual están en la [guía del repositorio](../../raspberry_mqtt_v2_actualizado/RUBRICA_FINAL.md).

**Guarda** una captura de los cuatro servicios activos y el acceso al dashboard. Lleva el procedimiento en el mismo equipo que usarás en la sustentación.
