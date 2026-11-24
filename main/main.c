/**
 * @file main.c
 * @brief Orquestador Principal de la Tostadora de Café IoT con FreeRTOS y ESP32 Dual-Core.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note ARQUITECTURA FREERTOS Y RÚBRICA DE SISTEMAS EMBEBIDOS / TIEMPO REAL:
 * =========================================================================================
 * 1. TAREAS MULTITAREA (Tasks):
 *    - roaster_control_task      [Pri 5, Core 1, 4096B]: Lazo de control determinístico (20 ms / 50 Hz).
 *                                                        Consume eventos de la cola y ejecuta la FSM.
 *    - emergency_supervisor_task [Pri 6, Core 1, 2048B]: Tarea de máxima prioridad reactiva.
 *                                                        Bloqueada en semáforo binario para corte térmico
 *                                                        con reacción inmediata tras confirmar la sobretemperatura.
 *    - sensor_acquisition_task   [Pri 4, Core 1, 3072B]: Adquisición periódica con vTaskDelayUntil (100 ms).
 *    - button_monitor_task       [Pri 3, Core 1, 2048B]: Sondeo y filtrado antirrebote de botones físicos (20 ms).
 *    - ui_datalogger_task        [Pri 2, Core 1, 4096B]: Refresco OLED SSD1306, MicroSD FATFS y UART (1 Hz).
 *                                                        Registra marca de agua de pila cada 30 s.
 *    - hx711_freertos_task       [Pri 4, Core 1, 4096B]: Adquisición y filtrado de celda de carga de 24 bits.
 *    - mqtt_task                 [Pri 3, Core 0, 4096B]: Telemetría MQTT cada 2 s, eventos discretos y
 *                                                        suscripción a comandos. Espera EVT_WIFI_CONNECTED.
 *
 * 2. COLAS INTER-TAREAS (Queues - IPC):
 *    - s_cmd_queue  (en roaster_fsm): Desacopla fuentes de comandos.
 *      * Productores: button_monitor_task (Core 1) y mqtt_task (Core 0 vía MQTT comando).
 *      * Consumidor:  roaster_control_task (Core 1).
 *    - s_evt_queue  (en mqtt_manager): Eventos discretos hacia mqtt_task.
 *      * Productores: sensor_acquisition_task, emergency_supervisor_task.
 *      * Consumidor:  mqtt_task (Core 0).
 *
 * 3. SEMÁFOROS, MUTEX Y EVENT GROUP (Synchronization):
 *    - s_fsm_mutex:    Mutex con herencia de prioridad que protege la telemetría y variables FSM.
 *    - s_emergency_sem: Semáforo binario de emergencia para corte térmico preventivo.
 *    - s_weight_mutex: Mutex del HX711 que protege s_filtered_weight_g.
 *    - system_events:  EventGroup global con bits:
 *        EVT_WIFI_CONNECTED, EVT_MQTT_CONNECTED, EVT_SD_OK, EVT_EMERGENCY, EVT_ROASTING.
 * =========================================================================================
 */

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "driver/i2c_master.h"

#include "config_pins.h"
#include "i2c_bus_manager.h"
#include "spi_bus_manager.h"
#include "actuators.h"
#include "sensor_max6675.h"
#include "sensor_hx711.h"
#include "sensor_ina226.h"
#include "rtc_ds3231.h"
#include "sdcard_logger.h"
#include "oled_display.h"
#include "button_controller.h"
#include "roaster_fsm.h"
#include "wifi_manager.h"
#include "serial_telemetry.h"
#include "system_events.h"
#include "mqtt_manager.h"

static const char *TAG = "MAIN_APP";

/* =========================================================================
 * Handles de tareas (para monitoreo de pila)
 * ========================================================================= */
static TaskHandle_t s_emerg_task_handle    = NULL; ///< Handle: emergency_supervisor_task
static TaskHandle_t s_roaster_task_handle  = NULL; ///< Handle: roaster_control_task
static TaskHandle_t s_sensor_task_handle   = NULL; ///< Handle: sensor_acquisition_task
static TaskHandle_t s_button_task_handle   = NULL; ///< Handle: button_monitor_task
static TaskHandle_t s_ui_task_handle       = NULL; ///< Handle: ui_datalogger_task

/* =========================================================================
 * TAREA 1: roaster_control_task (Prioridad 5 - Control Determinístico FSM)
 * ========================================================================= */
/**
 * @brief Tarea periódica de control FreeRTOS (Ciclo estricto de 20 ms / 50 Hz).
 *        Consume comandos de la cola FreeRTOS, evalúa transiciones de estado
 *        y modula los actuadores PWM de potencia.
 */
static void roaster_control_task(void *pvParameters)
{
    ESP_LOGI("ROASTER_TASK", "Tarea de control FSM iniciada (Prioridad 5, Core 1, 50 Hz)...");
    vTaskDelay(pdMS_TO_TICKS(1000)); // Espera de estabilización de periféricos

    const TickType_t xPeriod = pdMS_TO_TICKS(20);
    TickType_t xLastWakeTime = xTaskGetTickCount();

    while (1) {
        // Ejecuta la máquina de estados y consume la cola de comandos FreeRTOS
        roaster_fsm_process_20ms();

        // Demora determinística de tiempo real estricta
        vTaskDelayUntil(&xLastWakeTime, xPeriod);
    }
}

/* =========================================================================
 * TAREA 2: emergency_supervisor_task (Prioridad 6 - Máxima Seguridad)
 * ========================================================================= */
/**
 * @brief Tarea de supervisión de emergencia térmica en tiempo real.
 *        Permanece bloqueada en un semáforo binario. Cuando se detecta
 *        sobretemperatura (>= EMERGENCY_TEMP_CUTOFF_C), se desbloquea por
 *        preempción con reacción inmediata tras confirmar la sobretemperatura
 *        y fuerza los actuadores a modo seguro sin depender del lazo FSM.
 *
 * @note  Ningún código nuevo de MQTT, logs externos ni accesos bloqueantes
 *        puede añadirse aquí. Solo control directo de hardware.
 */
static void emergency_supervisor_task(void *pvParameters)
{
    ESP_LOGI("EMERGENCY_TASK", "Tarea de corte térmico de emergencia iniciada (Prioridad 6, Core 1)...");
    SemaphoreHandle_t sem = roaster_fsm_get_emergency_sem();

    while (1) {
        // Bloqueo total hasta recibir señal del semáforo binario
        if (xSemaphoreTake(sem, portMAX_DELAY) == pdTRUE) {
            // Reacción inmediata tras confirmar la sobretemperatura
            ptc_set_power(0);                      // Apagar resistencia PTC
            blower_set_power(255);                 // Blower al 100% para disipar calor
            motor_set_speed(MOTOR_DUTY_MAX_POWER); // Motor activo para evitar apelmazamiento
            roaster_fsm_set_emergency_state();     // Fijar estado FSM de Emergencia

            float temp = roaster_fsm_get_real_temp();
            ESP_LOGE("EMERGENCY_TASK", "==========================================================");
            ESP_LOGE("EMERGENCY_TASK", "!!! CORTE DE SEGURIDAD DISPARADO POR SEMÁFORO BINARIO !!!");
            ESP_LOGE("EMERGENCY_TASK", "  Temperatura: %.1f C >= %.1f C. Hardware asegurado.", temp, EMERGENCY_TEMP_CUTOFF_C);
            ESP_LOGE("EMERGENCY_TASK", "==========================================================");
        }
    }
}

/* =========================================================================
 * TAREA 3: sensor_acquisition_task (Prioridad 4 - Adquisición Periódica)
 * ========================================================================= */
/**
 * @brief Tarea de adquisición de variables físicas de los sensores.
 *        Muestrea MAX6675 (300 ms), INA226 (1 s) y DS3231 (1 s), y actualiza
 *        la telemetría protegida por Mutex FreeRTOS.
 *
 * @note Usa vTaskDelayUntil para periodos determinísticos sin deriva
 *       acumulada, garantizando muestreo exacto a 100 ms por ciclo.
 *       El umbral de emergencia es EMERGENCY_TEMP_CUTOFF_C de config_pins.h.
 *       La alarma se dispara UNA sola vez cuando acumula 10 muestras consecutivas.
 */
static void sensor_acquisition_task(void *pvParameters)
{
    ESP_LOGI("SENSOR_TASK", "Tarea de adquisición de sensores iniciada (Prioridad 4, Core 1)...");
    vTaskDelay(pdMS_TO_TICKS(1200));

    const TickType_t xPeriod = pdMS_TO_TICKS(100);
    TickType_t xLastWakeTime = xTaskGetTickCount();

    int ms_counter = 0;
    char dt_str[24] = "----/--/-- --:--:--";
    char tm_str[12] = "--:--:--";
    float v = 0.0f, a = 0.0f, w = 0.0f;
    float temp_c = 0.0f;
    bool tc_conn = false;

    while (1) {
        // Espera determinística de 100 ms con vTaskDelayUntil (sin deriva acumulada)
        vTaskDelayUntil(&xLastWakeTime, xPeriod);
        ms_counter += 100;

        // 1. Muestreo de Termocupla MAX6675 cada 300 ms (ADC interno >= 220 ms)
        if ((ms_counter % 300) == 0) {
            sensor_max6675_read(&temp_c, &tc_conn);
            roaster_fsm_update_temperature(temp_c, tc_conn);

            /*
             * Alarma de Emergencia: filtro de 10 muestras consecutivas (3 segundos)
             * al superar EMERGENCY_TEMP_CUTOFF_C. Se dispara UNA sola vez verificando
             * el bit EVT_EMERGENCY para no llamar a roaster_fsm_trigger_emergency()
             * repetidamente. El contador se satura en 254 para evitar desbordamiento
             * de uint8_t y no volver al valor 0.
             */
            static uint8_t s_overtemp_samples = 0;
            EventGroupHandle_t eg = system_events_get();

            if (tc_conn && temp_c >= EMERGENCY_TEMP_CUTOFF_C && temp_c <= 500.0f) {
                if (s_overtemp_samples < 254) {
                    s_overtemp_samples++;
                }
                if (s_overtemp_samples >= 10) {
                    // Verificar que EVT_EMERGENCY no esté ya activo (disparo único)
                    EventBits_t bits = (eg != NULL)
                        ? xEventGroupGetBits(eg)
                        : 0;
                    if (!(bits & EVT_EMERGENCY)) {
                        ESP_LOGE("SENSOR_TASK",
                                 "!SOBRETEMPERATURA CRÍTICA SOSTENIDA (%.1f C >= %.1f C)! Activando semáforo...",
                                 temp_c, EMERGENCY_TEMP_CUTOFF_C);
                        roaster_fsm_trigger_emergency();
                    }
                }
            } else {
                s_overtemp_samples = 0;
            }
        }

        // 2. Muestreo de Medidor INA226 y Reloj RTC DS3231 cada 1000 ms (1 segundo)
        if (ms_counter >= 1000) {
            ms_counter = 0;
            sensor_ina226_read(&v, &a, &w);
            float rtc_temp = 0.0f;
            rtc_ds3231_read(dt_str, tm_str, &rtc_temp);
            roaster_fsm_update_electrical_and_time(v, a, w, dt_str, tm_str);
        }
    }
}

/* =========================================================================
 * TAREA 4: button_monitor_task (Prioridad 3 - Productor de Comandos Locales)
 * ========================================================================= */
/**
 * @brief Tarea de monitoreo de botones físicos con filtrado antirrebote.
 *        Actúa como PRODUCTOR en la cola FreeRTOS, empaquetando pulsaciones
 *        en comandos roaster_cmd_t y enviándolos hacia la cola de control.
 */
static void button_monitor_task(void *pvParameters)
{
    ESP_LOGI("BUTTON_TASK", "Tarea de monitoreo de pulsadores iniciada (Prioridad 3, Core 1)...");
    const TickType_t xPeriod = pdMS_TO_TICKS(20);
    TickType_t xLastWakeTime = xTaskGetTickCount();

    while (1) {
        button_controller_poll();

        // Botón 3 (GPIO 16): Click corto = Cambiar Modo / Sostenido = Tara de Celda
        if (button_check_long_pressed(BTN_INDEX_MODE_TARE)) {
            ESP_LOGI("BUTTON_TASK", ">>> [BOTON GPIO 16] Tara sostenida <<<");
            roaster_cmd_t cmd = { .type = ROASTER_CMD_TARE };
            roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
        } else if (button_check_pressed(BTN_INDEX_MODE_TARE)) {
            ESP_LOGI("BUTTON_TASK", ">>> [BOTON GPIO 16] Cambio de modo <<<");
            roaster_cmd_t cmd = { .type = ROASTER_CMD_CYCLE_MODE };
            roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
        }

        // Botón 1 (GPIO 13): Iniciar Tostión DIRECTAMENTE / Detener deliberado sostenido
        if (button_check_long_pressed(BTN_INDEX_START_STOP)) {
            // Pulsación LARGA (>= 1.5s): Detener deliberadamente la tostión
            ESP_LOGW("BUTTON_TASK", ">>> [BOTON GPIO 13] Pulsación LARGA detectada -> STOP deliberado <<<");
            roaster_cmd_t cmd = { .type = ROASTER_CMD_STOP };
            roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
        } else if (button_check_pressed(BTN_INDEX_START_STOP)) {
            sys_state_t st = roaster_fsm_get_state();
            if (st == SYS_STATE_ROASTING) {
                // Durante tostión activa, una pulsación corta no la detiene (inmune a ruido EMI de 15A en GPIO 13)
                ESP_LOGI("BUTTON_TASK", ">>> [BOTON GPIO 13] Tostión activa: pulsación corta ignorada (mantener 1.5s para STOP) <<<");
            } else {
                // Desde STANDBY, PREHEAT, CARGA o COOLDOWN -> INICIAR TOSTIÓN DIRECTAMENTE (sin compuertas)
                ESP_LOGI("BUTTON_TASK", ">>> [BOTON GPIO 13] !INICIO DIRECTO DE TOSTIÓN! <<<");
                roaster_cmd_t cmd = { .type = ROASTER_CMD_START_ROAST };
                roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
            }
        }

        // Botón 2 (GPIO 33): Pausar / Continuar
        if (button_check_pressed(BTN_INDEX_PAUSE_RESUME)) {
            ESP_LOGI("BUTTON_TASK", ">>> [BOTON GPIO 33] Pausa / Continuar <<<");
            roaster_cmd_t cmd = { .type = ROASTER_CMD_PAUSE_RESUME };
            roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
        }

        vTaskDelayUntil(&xLastWakeTime, xPeriod);
    }
}

/* =========================================================================
 * TAREA 5: ui_datalogger_task (Prioridad 2 - Visualización y Almacenamiento)
 * ========================================================================= */
/**
 * @brief Tarea de interfaz gráfica y registro en tarjeta SD (1 Hz).
 *        Al estar asignada a menor prioridad (Prioridad 2), los accesos
 *        I2C al display y escrituras SPI en FATFS MicroSD no afectan
 *        la precisión del lazo de control determinístico de 20 ms.
 *        Registra la marca de agua mínima de pila de cada tarea cada 30 s.
 */
static void ui_datalogger_task(void *pvParameters)
{
    ESP_LOGI("UI_TASK", "Tarea de visualización OLED y DataLogger SD iniciada (Prioridad 2, Core 1)...");
    vTaskDelay(pdMS_TO_TICKS(1500)); // Esperar estabilización

    static uint32_t s_hb_seq     = 20;
    static uint8_t  s_hb_counter = 0;
    static uint32_t s_wm_counter = 0; ///< Contador para marca de agua de pila (30 s)

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000)); // Frecuencia de 1 Hz

        // 1. Obtención segura de telemetría protegida por Mutex
        roaster_telemetry_t t;
        roaster_fsm_get_telemetry(&t);

        // 2. Mapeo de etiqueta de fase para Display OLED
        const char *phase_title = "LISTO";
        switch (roaster_fsm_get_state()) {
            case SYS_STATE_STANDBY:    phase_title = "LISTO";    break;
            case SYS_STATE_PREHEATING: phase_title = "PRECAL";   break;
            case SYS_STATE_CHARGING:   phase_title = "CARGA";    break;
            case SYS_STATE_ROASTING:   phase_title = "TOST";     break;
            case SYS_STATE_PAUSED:     phase_title = "PAUSA";    break;
            case SYS_STATE_COOLDOWN:   phase_title = "ENFRIA";   break;
            case SYS_STATE_EMERGENCY:  phase_title = "!ALERTA!"; break;
        }

        // 3. Renderizado gráfico en pantalla OLED SSD1306
        oled_display_render_dashboard(
            phase_title,
            t.time_elapsed_sec,
            t.time_config_sec,
            t.mode + 1,
            t.mode_name,
            t.pwm_blw,
            t.pwm_ptc,
            t.pwm_mtr,
            t.temp_actual,
            t.tc_connected,
            t.weight_g,
            t.sd_ok,
            t.wifi_connected,
            t.rtc_time
        );

        // 4. Registro en tarjeta MicroSD FATFS durante tostión activa
        if (roaster_fsm_get_state() == SYS_STATE_ROASTING) {
            sdcard_logger_record(
                t.time_elapsed_sec,
                t.rtc_time,
                "TOSTION",
                t.mode_name,
                t.temp_actual,
                t.weight_g,
                t.pwm_mtr,
                t.pwm_blw,
                t.pwm_ptc,
                10.0f,
                (t.power_w / 10.0f),
                t.power_w
            );
        }

        // 5. Emisión de trama serial Heartbeat UART cada 5 segundos
        s_hb_counter++;
        if (s_hb_counter >= 5) {
            s_hb_counter = 0;
            s_hb_seq += 5;

            uint16_t err_flags = ERR_FLAG_NONE;
            if (!t.tc_connected) err_flags |= ERR_FLAG_TC_DISCONNECTED;
            if (t.temp_actual >= EMERGENCY_TEMP_CUTOFF_C) err_flags |= ERR_FLAG_OVERTEMPERATURE;
            if (!sensor_hx711_is_available()) err_flags |= ERR_FLAG_HX711_OFFLINE;
            if (!t.sd_ok) err_flags |= ERR_FLAG_SD_NOT_MOUNTED;
            if (t.pwm_ptc > 0 && t.pwm_blw == 0) err_flags |= ERR_FLAG_INTERLOCK_BLOWER;

            float lv = 0.0f, la = 0.0f, lw = 0.0f;
            roaster_fsm_get_electrical(&lv, &la, &lw);

            serial_frame_data_t f_data = {
                .heartbeat_num = s_hb_seq,
                .datetime_str  = t.rtc_time,
                .volts         = lv,
                .amps          = la,
                .watts         = lw,
                .energy_wh     = t.energy_kwh * 1000.0f,
                .weight_g      = t.weight_g,
                .temp_c        = t.temp_actual,
                .state_str     = phase_title,
                .mode_num      = t.mode + 1,
                .mode_name     = t.mode_name,
                .ptc_active    = (t.pwm_ptc > 0),
                .blower_pct    = (uint8_t)t.pwm_blw,
                .motor_pct     = (uint8_t)t.pwm_mtr,
                .error_flags   = err_flags
            };

            serial_telemetry_send_heartbeat(&f_data);
        }

        // 6. Registro de marca de agua de pila FreeRTOS cada 30 s
        s_wm_counter++;
        if (s_wm_counter >= 30) {
            s_wm_counter = 0;
            ESP_LOGI("STACK_WM", "Marca de agua mínima de pila (palabras libres):");
            if (s_emerg_task_handle)   ESP_LOGI("STACK_WM", "  emerg_task:        %u", uxTaskGetStackHighWaterMark(s_emerg_task_handle));
            if (s_roaster_task_handle) ESP_LOGI("STACK_WM", "  roaster_fsm_task:  %u", uxTaskGetStackHighWaterMark(s_roaster_task_handle));
            if (s_sensor_task_handle)  ESP_LOGI("STACK_WM", "  sensor_task:       %u", uxTaskGetStackHighWaterMark(s_sensor_task_handle));
            if (s_button_task_handle)  ESP_LOGI("STACK_WM", "  button_task:       %u", uxTaskGetStackHighWaterMark(s_button_task_handle));
            if (s_ui_task_handle)      ESP_LOGI("STACK_WM", "  ui_datalog_task:   %u", uxTaskGetStackHighWaterMark(s_ui_task_handle));
        }
    }
}

/* =========================================================================
 * PUNTO DE ENTRADA PRINCIPAL: app_main
 * ========================================================================= */
void app_main(void)
{
    ESP_LOGI(TAG, "==========================================================");
    ESP_LOGI(TAG, "  SISTEMA EMBEBIDO DE TOSTIÓN DE CAFÉ IoT - ESP32");
    ESP_LOGI(TAG, "  Ingeniería Electrónica y Telecomunicaciones");
    ESP_LOGI(TAG, "  Arquitectura FreeRTOS: Tareas, Colas (IPC), Semáforos y Event Group");
    ESP_LOGI(TAG, "==========================================================");

    // 0. Inicializar Event Group global ANTES que cualquier otro módulo
    system_events_init();

    // 1. Inicializar actuadores de potencia (LEDC PWM + Mutex de actuadores)
    ESP_ERROR_CHECK(actuators_init());

    // 2. Inicializar buses maestros compartidos (I2C y SPI)
    i2c_bus_manager_init();
    spi_bus_manager_init();

    // 2b. DIAGNÓSTICO: Escanear el bus I2C para detectar todos los dispositivos conectados
    {
        i2c_master_bus_handle_t bus = i2c_bus_manager_get_handle();
        if (bus != NULL) {
            ESP_LOGI(TAG, "--- SCAN I2C: buscando dispositivos en 0x08..0x77 ---");
            int found = 0;
            for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
                esp_err_t probe = i2c_master_probe(bus, addr, 20);
                if (probe == ESP_OK) {
                    ESP_LOGI(TAG, "  >>> Dispositivo I2C encontrado en: 0x%02X <<<", addr);
                    found++;
                }
            }
            if (found == 0) {
                ESP_LOGW(TAG, "  !!! SCAN I2C: Ningún dispositivo encontrado. Revisar cableado SDA/SCL/GND/VCC !!!");
            } else {
                ESP_LOGI(TAG, "--- SCAN I2C: %d dispositivo(s) encontrado(s) ---", found);
            }
        }
    }

    // 3. Inicializar periféricos I2C (Display OLED, INA226, RTC DS3231)
    oled_display_init();
    sensor_ina226_init();
    rtc_ds3231_init();

    // 4. Inicializar periféricos SPI (MAX6675 y MicroSD FATFS)
    sensor_max6675_init();
    sdcard_logger_init(); // Activa EVT_SD_OK si monta exitosamente

    // 5. Inicializar entradas físicas y celda de carga HX711
    //    (lanza hx711_task internamente + crea Mutex del peso)
    button_controller_init();
    ESP_ERROR_CHECK(sensor_hx711_init());

    // 6. Inicializar Máquina de Estados, Cola de comandos y Semáforos FreeRTOS
    ESP_ERROR_CHECK(roaster_fsm_init());

    // 7. Inicializar conectividad inalámbrica WiFi (Core 0)
    //    Activa EVT_WIFI_CONNECTED al obtener IP del router
    wifi_manager_init();

    // 8. Inicializar gestor MQTT (lanza mqtt_task en Core 0, Pri 3)
    //    mqtt_task espera EVT_WIFI_CONNECTED antes de conectar al broker
    ESP_ERROR_CHECK(mqtt_manager_init());

    // 9. Inicializar formateador de telemetría serial UART
    serial_telemetry_init();

    ESP_LOGI(TAG, "Módulos de hardware listos. Lanzando tareas FreeRTOS en Core 1...");

    BaseType_t ret;

    // 9a. Tarea de Emergencia (Prioridad 6 - Máxima prioridad reactiva)
    //     Bloqueada en semáforo binario s_emergency_sem hasta sobretemperatura
    ret = xTaskCreatePinnedToCore(
        emergency_supervisor_task,
        "emerg_task",
        2048,
        NULL,
        6,
        &s_emerg_task_handle,
        1
    );
    configASSERT(ret == pdPASS);

    // 9b. Tarea de Control FSM (Prioridad 5 - Lazo determinístico de 20 ms / 50 Hz)
    //     Consumidor de la cola s_cmd_queue
    ret = xTaskCreatePinnedToCore(
        roaster_control_task,
        "roaster_fsm_task",
        4096,
        NULL,
        5,
        &s_roaster_task_handle,
        1
    );
    configASSERT(ret == pdPASS);

    // 9c. Tarea de Adquisición de Sensores (Prioridad 4 - MAX6675, INA226, RTC)
    //     Periodo determinístico de 100 ms con vTaskDelayUntil (sin deriva)
    ret = xTaskCreatePinnedToCore(
        sensor_acquisition_task,
        "sensor_task",
        3072,
        NULL,
        4,
        &s_sensor_task_handle,
        1
    );
    configASSERT(ret == pdPASS);

    // 9d. Tarea de Monitoreo de Botones (Prioridad 3 - Productor de eventos)
    //     Productor en la cola s_cmd_queue mediante roaster_fsm_post_command
    ret = xTaskCreatePinnedToCore(
        button_monitor_task,
        "button_task",
        2048,
        NULL,
        3,
        &s_button_task_handle,
        1
    );
    configASSERT(ret == pdPASS);

    // 9e. Tarea de Display OLED y DataLogger SD (Prioridad 2 - E/S pesada a 1 Hz)
    //     Lee telemetría con roaster_fsm_get_telemetry (protegida por Mutex)
    ret = xTaskCreatePinnedToCore(
        ui_datalogger_task,
        "ui_datalog_task",
        4096,
        NULL,
        2,
        &s_ui_task_handle,
        1
    );
    configASSERT(ret == pdPASS);

    ESP_LOGI(TAG, ">>> SISTEMA OPERATIVO FREERTOS Y COMUNICACIONES ACTIVOS EXITOSAMENTE <<<");
}
