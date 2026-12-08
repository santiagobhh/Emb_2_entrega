/**
 * @file main.c
 * @brief Orquestador Principal de la Tostadora de Café IoT con FreeRTOS y ESP32 Dual-Core.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note ARQUITECTURA FREERTOS Y RÚBRICA DE SISTEMAS EMBEBIDOS / TIEMPO REAL:
 * =========================================================================================
 * 1. TAREAS MULTITAREA (Tasks):
 *    - emerg_task        [Pri 6, Core 1, 2048B]: Máxima prioridad reactiva. Bloqueada en
 *                                                s_emergency_sem para corte térmico inmediato.
 *    - roaster_fsm_task  [Pri 5, Core 1, 4096B]: Lazo de control determinístico (20 ms / 50 Hz).
 *                                                Consume eventos de s_cmd_queue y ejecuta FSM.
 *    - sensor_task       [Pri 4, Core 1, 3072B]: Adquisición periódica con vTaskDelayUntil (100 ms):
 *                                                MAX6675 (300 ms) y hora local del reloj (1 s).
 *    - button_task       [Pri 3, Core 1, 2048B]: Sondeo y antirrebote de botones físicos (20 ms).
 *    - ui_datalog_task   [Pri 2, Core 1, 4096B]: Refresco OLED SSD1306, CSV tostion.csv, UART y
 *                                                log cada 30 s de marca de agua de pila + latencia SD.
 *    - data_pipeline     [Pri 2, Core 1, 6144B]: Muestreo cada 2 s con vTaskDelayUntil. Construye
 *                                                JSON v1 (ts UTC, seq NVS) y detecta eventos discretos.
 *    - store_writer      [Pri 1, Core 1, 5632B]: Consumidor de s_write_queue; escribe el CSV persistente
 *                                                con fsync controlado, anillo RAM (64) y remontaje 10 s.
 *    - mqtt_task         [Pri 3, Core 0, 6144B]: Reenvío store-and-forward QoS 1 desde data_store
 *                                                (ventana 8, PUBACK, backoff exponencial ±20%).
 *    - time_svc_task     [Pri 2, Core 0, 3072B]: Hora UTC desde DS3231 y ajuste cada 10 min.
 *
 * 2. COLAS INTER-TAREAS (Queues - IPC):
 *    - s_cmd_queue    (en roaster_fsm):  Comandos de control (productores: botones y mqtt_task;
 *                                        consumidor: roaster_fsm_task).
 *    - s_write_queue  (en data_store):   Cola de mensajes profundidad 16 (productor: data_pipeline_task;
 *                                        consumidor: store_writer_task). Timeout 0 (no bloqueante).
 *
 * 3. SEMÁFOROS, MUTEX Y EVENT GROUP (Synchronization):
 *    - s_fsm_mutex:     Mutex con herencia de prioridad que protege telemetría y FSM.
 *    - s_emergency_sem: Semáforo binario de emergencia para corte térmico preventivo.
 *    - s_sd_mutex / s_store_mutex: Protección de acceso concurrente a MicroSD FATFS y outbox.
 *    - system_events:   EventGroup global con bits:
 *        EVT_WIFI_CONNECTED, EVT_MQTT_CONNECTED, EVT_SD_OK,
 *        EVT_EMERGENCY, EVT_ROASTING, EVT_TIME_VALID.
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
#include "esp_timer.h"
#include "nvs_flash.h"
#include "driver/i2c_master.h"

#include "config_pins.h"
#include "i2c_bus_manager.h"
#include "spi_bus_manager.h"
#include "actuators.h"
#include "sensor_max6675.h"
#include "sensor_bme280.h"
#include "rtc_ds3231.h"
#include "sdcard_logger.h"
#include "oled_display.h"
#include "button_controller.h"
#include "roaster_fsm.h"
#include "wifi_manager.h"
#include "serial_telemetry.h"
#include "system_events.h"
#include "time_service.h"
#include "data_store.h"
#include "mqtt_manager.h"
#include "telemetry_v2.h"
#include <stdatomic.h>

static const char *TAG = "MAIN_APP";

/* =========================================================================
 * Handles de tareas (para monitoreo de marca de agua de pila)
 * ========================================================================= */
static TaskHandle_t s_emerg_task_handle    = NULL; ///< Handle: emergency_supervisor_task
static TaskHandle_t s_roaster_task_handle  = NULL; ///< Handle: roaster_control_task
static TaskHandle_t s_sensor_task_handle   = NULL; ///< Handle: sensor_acquisition_task
static TaskHandle_t s_button_task_handle   = NULL; ///< Handle: button_monitor_task
static TaskHandle_t s_ui_task_handle       = NULL; ///< Handle: ui_datalogger_task
static TaskHandle_t s_pipeline_task_handle = NULL; ///< Handle: data_pipeline_task
static portMUX_TYPE s_stack_stats_mux = portMUX_INITIALIZER_UNLOCKED;
static unsigned s_stack_bytes[TELEMETRY_STACK_TASK_COUNT];
static bool s_stack_stats_valid = false;

#define STATE_EVENT_QUEUE_LEN 8
typedef struct {
    sys_state_t state;
    float temp_c;
    bool tc_fresh;
    telemetry_clock_t clock;
} state_event_t;

static QueueHandle_t s_state_events;
static StaticQueue_t s_state_events_control;
static uint8_t s_state_events_storage[STATE_EVENT_QUEUE_LEN * sizeof(state_event_t)];
static _Atomic unsigned s_state_events_dropped;

static void capture_state_event(sys_state_t state, float temp_c, bool tc_fresh)
{
    state_event_t event = {
        .state = state, .temp_c = temp_c, .tc_fresh = tc_fresh,
        .clock = telemetry_v2_capture_time(),
    };
    if (xQueueSend(s_state_events, &event, 0) != pdPASS) s_state_events_dropped++;
}

static void enqueue_state_events(void)
{
    static const struct { const char *state; const char *event; } names[] = {
        [SYS_STATE_STANDBY] = {"STANDBY", "standby"},
        [SYS_STATE_PREHEATING] = {"PREHEATING", "precalentamiento"},
        [SYS_STATE_CHARGING] = {"CHARGING", "carga_grano"},
        [SYS_STATE_ROASTING] = {"ROASTING", "inicio_tostion"},
        [SYS_STATE_PAUSED] = {"PAUSED", "pausa"},
        [SYS_STATE_COOLDOWN] = {"COOLDOWN", "enfriamiento"},
        [SYS_STATE_EMERGENCY] = {"EMERGENCY", "emergencia"},
    };
    state_event_t event;
    for (unsigned i = 0; i < STATE_EVENT_QUEUE_LEN && xQueueReceive(s_state_events, &event, 0) == pdPASS; i++) {
        telemetry_v2_enqueue_event_at(names[event.state].event, names[event.state].state,
                                      event.temp_c, event.tc_fresh, event.clock);
    }
    unsigned dropped = atomic_exchange(&s_state_events_dropped, 0);
    if (dropped) ESP_LOGW("PIPELINE", "Transiciones descartadas por cola de eventos llena: %u", dropped);
}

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
        roaster_fsm_process_20ms();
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
 */
static void emergency_supervisor_task(void *pvParameters)
{
    ESP_LOGI("EMERGENCY_TASK", "Tarea de corte térmico de emergencia iniciada (Prioridad 6, Core 1)...");
    SemaphoreHandle_t sem = roaster_fsm_get_emergency_sem();

    while (1) {
        if (xSemaphoreTake(sem, portMAX_DELAY) == pdTRUE) {
            ptc_set_power(0);
            blower_set_power(255);
            motor_set_speed(MOTOR_DUTY_MAX_POWER);
            roaster_fsm_set_emergency_state();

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
 *        Muestrea MAX6675 (300 ms) y actualiza la hora local
 *        desde el reloj del sistema en RAM (sin consultar RTC I2C en cada ciclo)
 *        y alimenta la telemetría protegida por Mutex FreeRTOS.
 */
static void sensor_acquisition_task(void *pvParameters)
{
    ESP_LOGI("SENSOR_TASK", "Tarea de adquisición de sensores iniciada (Prioridad 4, Core 1)...");
    vTaskDelay(pdMS_TO_TICKS(1200));

    const TickType_t xPeriod = pdMS_TO_TICKS(100);
    TickType_t xLastWakeTime = xTaskGetTickCount();

    int ms_counter = 0;
    char dt_str[24] = "----/--/-- --:--:--";
    float temp_c = 0.0f;
    bool tc_conn = false;

    while (1) {
        vTaskDelayUntil(&xLastWakeTime, xPeriod);
        ms_counter += 100;

        // 1. Muestreo de Termocupla MAX6675 cada 300 ms (ADC interno >= 220 ms)
        if ((ms_counter % 300) == 0) {
            sensor_max6675_read(&temp_c, &tc_conn);
            roaster_fsm_update_temperature(temp_c, tc_conn);

            static uint8_t s_overtemp_samples = 0;
            EventGroupHandle_t eg = system_events_get();

            if (tc_conn && temp_c >= EMERGENCY_TEMP_CUTOFF_C && temp_c <= 500.0f) {
                if (s_overtemp_samples < 254) {
                    s_overtemp_samples++;
                }
                if (s_overtemp_samples >= 10) {
                    EventBits_t bits = (eg != NULL) ? xEventGroupGetBits(eg) : 0;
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

        // 2. Formato de hora local cada 1000 ms desde el reloj del sistema.
        if (ms_counter >= 1000) {
            ms_counter = 0;
            time_service_format_local(dt_str, sizeof(dt_str), NULL, 0);
            roaster_fsm_update_datetime(dt_str);
        }
    }
}

/* =========================================================================
 * TAREA 4: button_monitor_task (Prioridad 3 - Productor de Comandos Locales)
 * ========================================================================= */
static void button_monitor_task(void *pvParameters)
{
    ESP_LOGI("BUTTON_TASK", "Tarea de monitoreo de pulsadores iniciada (Prioridad 3, Core 1)...");
    const TickType_t xPeriod = pdMS_TO_TICKS(20);
    TickType_t xLastWakeTime = xTaskGetTickCount();

    while (1) {
        button_controller_poll();

        if (button_check_pressed(BTN_INDEX_MODE)) {
            ESP_LOGI("BUTTON_TASK", ">>> [BOTON MODO] Cambio de modo <<<");
            roaster_cmd_t cmd = { .type = ROASTER_CMD_CYCLE_MODE };
            roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
        }

        if (button_check_long_pressed(BTN_INDEX_START_STOP)) {
            ESP_LOGW("BUTTON_TASK", ">>> [BOTON GPIO 13] Pulsación LARGA detectada -> STOP deliberado <<<");
            roaster_cmd_t cmd = { .type = ROASTER_CMD_STOP };
            roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
        } else if (button_check_pressed(BTN_INDEX_START_STOP)) {
            sys_state_t st = roaster_fsm_get_state();
            if (st == SYS_STATE_ROASTING) {
                ESP_LOGI("BUTTON_TASK", ">>> [BOTON GPIO 13] Tostión activa: pulsación corta ignorada (mantener 1.5s para STOP) <<<");
            } else {
                ESP_LOGI("BUTTON_TASK", ">>> [BOTON GPIO 13] !INICIO DIRECTO DE TOSTIÓN! <<<");
                roaster_cmd_t cmd = { .type = ROASTER_CMD_START_ROAST };
                roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
            }
        }

        if (button_check_pressed(BTN_INDEX_PAUSE_RESUME)) {
            ESP_LOGI("BUTTON_TASK", ">>> [BOTON PAUSA] Pausa / Continuar <<<");
            roaster_cmd_t cmd = { .type = ROASTER_CMD_PAUSE_RESUME };
            roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
        }

        vTaskDelayUntil(&xLastWakeTime, xPeriod);
    }
}

/* =========================================================================
 * TAREA 5: ui_datalogger_task (Prioridad 2 - OLED, CSV y Métricas cada 30 s)
 * ========================================================================= */
static void ui_datalogger_task(void *pvParameters)
{
    ESP_LOGI("UI_TASK", "Tarea de visualización OLED y DataLogger SD iniciada (Prioridad 2, Core 1)...");
    vTaskDelay(pdMS_TO_TICKS(1500));

    static uint32_t s_hb_seq     = 20;
    static uint8_t  s_hb_counter = 0;
    static uint32_t s_wm_counter = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000)); // Frecuencia de 1 Hz

        roaster_telemetry_t t;
        roaster_fsm_get_telemetry(&t);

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
            t.sd_ok,
            t.wifi_connected,
            t.rtc_time
        );

        // CSV histórico local durante tostión.
        if (roaster_fsm_get_state() == SYS_STATE_ROASTING) {
            sdcard_logger_record(
                t.time_elapsed_sec,
                t.rtc_time,
                "TOSTION",
                t.mode_name,
                t.temp_actual,
                t.pwm_mtr,
                t.pwm_blw,
                t.pwm_ptc
            );
        }

        s_hb_counter++;
        if (s_hb_counter >= 5) {
            s_hb_counter = 0;
            s_hb_seq += 5;

            uint16_t err_flags = ERR_FLAG_NONE;
            if (!t.tc_connected) err_flags |= ERR_FLAG_TC_DISCONNECTED;
            if (t.temp_actual >= EMERGENCY_TEMP_CUTOFF_C) err_flags |= ERR_FLAG_OVERTEMPERATURE;
            if (!t.sd_ok) err_flags |= ERR_FLAG_SD_NOT_MOUNTED;
            if (t.pwm_ptc > 0 && t.pwm_blw == 0) err_flags |= ERR_FLAG_INTERLOCK_BLOWER;

            serial_frame_data_t f_data = {
                .heartbeat_num = s_hb_seq,
                .datetime_str  = t.rtc_time,
                .energy_wh     = t.energy_kwh * 1000.0f,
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

        // Registro cada 30 s: marca de agua de pila de todas las tareas + tiempos de escritura SD
        s_wm_counter++;
        if (s_wm_counter >= 30) {
            s_wm_counter = 0;

            const TaskHandle_t tasks[TELEMETRY_STACK_TASK_COUNT] = {
                s_emerg_task_handle, s_roaster_task_handle, s_sensor_task_handle,
                s_button_task_handle, s_ui_task_handle, s_pipeline_task_handle,
                data_store_get_writer_task_handle(), mqtt_manager_get_task_handle(), time_service_get_task_handle(),
            };
            static const char *const names[TELEMETRY_STACK_TASK_COUNT] = {
                "emerg_task", "roaster_fsm_task", "sensor_task", "button_task", "ui_datalog_task",
                "data_pipeline", "store_writer", "mqtt_task", "time_svc_task",
            };
            unsigned bytes[TELEMETRY_STACK_TASK_COUNT] = {0};
            bool complete = true;
            ESP_LOGI("STACK_WM", "Marcas mínimas de pila libre en bytes:");
            for (size_t i = 0; i < TELEMETRY_STACK_TASK_COUNT; i++) {
                if (!tasks[i]) {
                    complete = false;
                    continue;
                }
                bytes[i] = uxTaskGetStackHighWaterMark(tasks[i]) * sizeof(StackType_t);
                ESP_LOGI("STACK_WM", "  %-18s %u", names[i], bytes[i]);
            }
            portENTER_CRITICAL(&s_stack_stats_mux);
            memcpy(s_stack_bytes, bytes, sizeof(bytes));
            s_stack_stats_valid = complete;
            portEXIT_CRITICAL(&s_stack_stats_mux);

            data_store_stats_t st;
            data_store_stats(&st);
            ESP_LOGI("SD_STATS", "Escrituras SD=%lu | prom=%lu us | max=%lu us | seq=%lu | ack=%lu | RAM=%lu | desc=%lu | libre=%lu%%",
                     (unsigned long)st.write_count,
                     (unsigned long)st.write_us_avg,
                     (unsigned long)st.write_us_max,
                     (unsigned long)st.seq_current,
                     (unsigned long)st.ack_seq,
                     (unsigned long)st.ram_ring_used,
                     (unsigned long)st.dropped_count,
                     (unsigned long)st.free_pct);
        }
    }
}

/* =========================================================================
 * TAREA 6: data_pipeline_task (Prioridad 2, Core 1, Pila 6144 B)
 * ========================================================================= */
typedef struct {
    uint32_t intervals;
    int64_t period_min_us;
    int64_t period_max_us;
    int64_t jitter_max_us;
    int64_t period_sum_us;
    int64_t jitter_sum_us;
} sample_period_stats_t;

static void record_sample_period(sample_period_stats_t *stats, int64_t period_us, int64_t target_us)
{
    int64_t jitter_us = period_us - target_us;
    if (jitter_us < 0) jitter_us = -jitter_us;
    if (!stats->intervals || period_us < stats->period_min_us) stats->period_min_us = period_us;
    if (period_us > stats->period_max_us) stats->period_max_us = period_us;
    if (jitter_us > stats->jitter_max_us) stats->jitter_max_us = jitter_us;
    stats->intervals++;
    stats->period_sum_us += period_us;
    stats->jitter_sum_us += jitter_us;
}

static void log_sample_period(const char *group, const sample_period_stats_t *stats)
{
    if (!stats->intervals) {
        ESP_LOGI("MET_MUESTREO", "%s n=0", group);
        return;
    }
    ESP_LOGI("MET_MUESTREO",
             "%s n=%lu periodo_us_min=%lld periodo_us_prom=%lld periodo_us_max=%lld jitter_us_prom=%lld jitter_us_max=%lld",
             group, (unsigned long)stats->intervals, (long long)stats->period_min_us,
             (long long)(stats->period_sum_us / stats->intervals), (long long)stats->period_max_us,
             (long long)(stats->jitter_sum_us / stats->intervals), (long long)stats->jitter_max_us);
}

/**
 * @brief Tarea periódica de construcción de tramas (2 s con vTaskDelayUntil).
 *        Lee telemetría protegida por mutex, toma ts UTC del sistema, asigna seq
 *        monotónico y envía tramas y eventos discretos hacia store_writer_task
 *        por cola (profundidad 16, timeout 0). Nunca accede directamente a la SD.
 */
static void data_pipeline_task(void *pvParameters)
{
    ESP_LOGI("PIPELINE", "data_pipeline_task iniciada (Core 1, Pri 2, pila 6144 B, periodo 2 s)...");
    vTaskDelay(pdMS_TO_TICKS(1800));

    const TickType_t xPeriod = pdMS_TO_TICKS(2000);
    TickType_t xLastWakeTime = xTaskGetTickCount();
    int64_t    prev_tick_us = 0;
    int64_t    prev_sample_us = 0;
    uint32_t   prev_write_epoch = 0;
    uint32_t   skipped_samples = 0;
    sample_period_stats_t periods[2] = {0};
    int64_t    next_metrics_us = esp_timer_get_time() + 30LL * 1000000LL;
    int64_t    next_store_log_us = next_metrics_us;
    int64_t    next_rtc_read_us = 0;
    int64_t    next_bme_log_us = 0;
    telemetry_rtc_t rtc = {0};

    bool last_tc_ok = roaster_fsm_is_tc_connected();

    EventGroupHandle_t eg = system_events_get();

    while (1) {
        vTaskDelayUntil(&xLastWakeTime, xPeriod);

        // ── 1. Medir periodo real de muestreo y alertar si se desvía > 20 % ──
        int64_t now_us = esp_timer_get_time();
        if (prev_tick_us > 0) {
            int64_t delta_ms = (now_us - prev_tick_us) / 1000LL;
            if (delta_ms < 1600 || delta_ms > 2400) {
                ESP_LOGW("PIPELINE", "Desviación de periodo >20%% en data_pipeline_task: %lld ms (objetivo 2000 ms).",
                         (long long)delta_ms);
            }
        }
        prev_tick_us = now_us;

        if (now_us >= next_rtc_read_us) {
            rtc.valid = rtc_ds3231_read_diagnostics(&rtc.osf, &rtc.temp_c) == ESP_OK;
            next_rtc_read_us = now_us + 10LL * 1000000LL;
        }

        // ── 2. Drenar transiciones y capturar telemetría protegida por mutex ──
        enqueue_state_events();
        roaster_telemetry_t t;
        memset(&t, 0, sizeof(t));
        roaster_fsm_get_telemetry(&t);

        EventBits_t bits = (eg != NULL) ? xEventGroupGetBits(eg) : 0;
        if (t.snapshot_valid) {
            telemetry_clock_t clock = telemetry_v2_capture_time();
            int64_t capture_us = esp_timer_get_time();
            uint32_t write_epoch = data_store_write_epoch();
            if (prev_sample_us > 0) {
                bool outbox_io = (prev_write_epoch & 1U) || write_epoch != prev_write_epoch;
                record_sample_period(&periods[outbox_io], capture_us - prev_sample_us, 2000000LL);
            }
            prev_sample_us = capture_us;
            prev_write_epoch = write_epoch;
            unsigned stack_bytes[TELEMETRY_STACK_TASK_COUNT];
            portENTER_CRITICAL(&s_stack_stats_mux);
            bool stack_valid = s_stack_stats_valid;
            memcpy(stack_bytes, s_stack_bytes, sizeof(stack_bytes));
            portEXIT_CRITICAL(&s_stack_stats_mux);
            bme280_sample_t ambient;
            esp_err_t ambient_result = sensor_bme280_read(&ambient);
            telemetry_v2_enqueue_sample(&t, bits, &rtc, ambient_result == ESP_OK ? &ambient : NULL,
                                        stack_valid ? stack_bytes : NULL, clock);
            if (now_us >= next_bme_log_us) {
                if (ambient_result == ESP_OK) {
                    ESP_LOGI("BME280", "T ambiente=%.2f C, P=%.2f hPa, HR=%.2f %%",
                             ambient.temp_c, ambient.pressure_hpa, ambient.humidity_pct);
                } else {
                    ESP_LOGW("BME280", "Sin lectura ambiental (%s)", esp_err_to_name(ambient_result));
                }
                next_bme_log_us = now_us + 30LL * 1000000LL;
            }
        } else {
            skipped_samples++;
        }

        if (now_us >= next_metrics_us) {
            log_sample_period("sin_io_outbox", &periods[0]);
            log_sample_period("con_io_outbox", &periods[1]);
            ESP_LOGI("MET_MUESTREO", "snapshots_omitidos=%lu", (unsigned long)skipped_samples);
            memset(periods, 0, sizeof(periods));
            next_metrics_us = now_us + 30LL * 1000000LL;
        }
        if (now_us >= next_store_log_us) {
            data_store_stats_t stats;
            if (data_store_try_stats(&stats)) {
                ESP_LOGI("MET_SD",
                         "generados=%lu encolados=%lu descartes_precola=%lu descartes_almacen=%lu lineas_flush=%lu io_n=%lu io_us_prom=%lu io_us_max=%lu fsync_errores=%lu ram=%lu remontajes=%lu",
                         (unsigned long)stats.generated_count, (unsigned long)stats.enqueued_count,
                         (unsigned long)stats.generation_drops,
                         (unsigned long)stats.dropped_count, (unsigned long)stats.sd_appends,
                         (unsigned long)stats.write_count, (unsigned long)stats.write_us_avg,
                         (unsigned long)stats.write_us_max, (unsigned long)stats.fsync_errors,
                         (unsigned long)stats.ram_ring_used, (unsigned long)stats.remount_count);
                next_store_log_us = now_us + 30LL * 1000000LL;
            }
        }

        // ── 3. Detectar fallos de sensores/almacenamiento ──
        bool        cur_tc_ok = t.snapshot_valid ? t.tc_connected : last_tc_ok;

        // Termocupla pasa de conectada a desconectada
        if (!cur_tc_ok && last_tc_ok) {
            telemetry_v2_enqueue_event("falla_termocupla", "TC_ERROR", &t);
        }
        last_tc_ok = cur_tc_ok;

        // Error de SD / disco lleno con datos sin confirmar
        if (data_store_consume_sd_error()) {
            telemetry_v2_enqueue_event("sd_error", "SD_ERROR", &t);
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
    ESP_LOGI(TAG, "  Arquitectura FreeRTOS + Store-and-Forward MQTT/SD + UTC");
    ESP_LOGI(TAG, "==========================================================");

    // 0. Inicializar Event Group global y NVS ANTES que cualquier otro módulo
    system_events_init();
    esp_err_t nvs_ret = nvs_flash_init();
    ESP_ERROR_CHECK(nvs_ret);

    // 1. Inicializar actuadores de potencia (LEDC PWM + Mutex de actuadores)
    ESP_ERROR_CHECK(actuators_init());

    // 2. Inicializar el bus I2C compartido y el SPI2 de la MicroSD.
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

    // 3. Inicializar periféricos I2C (display OLED y RTC DS3231).
    oled_display_init();
    rtc_ds3231_init();
    sensor_bme280_init();

    // 4. Inicializar periféricos SPI (MAX6675 y MicroSD FATFS)
    sensor_max6675_init();
    sdcard_logger_init(); // Activa EVT_SD_OK si monta exitosamente

    // 5. Inicializar la hora UTC desde el DS3231.
    ESP_ERROR_CHECK(time_service_init());

    // 6. Inicializar el respaldo CSV y el reenvío store-and-forward.
    ESP_ERROR_CHECK(data_store_init());

    // 7. Inicializar entradas físicas
    button_controller_init();

    // 8. Inicializar Máquina de Estados, Cola de comandos y Semáforos FreeRTOS
    s_state_events = xQueueCreateStatic(STATE_EVENT_QUEUE_LEN, sizeof(state_event_t),
                                       s_state_events_storage, &s_state_events_control);
    ESP_ERROR_CHECK(roaster_fsm_init(capture_state_event));

    // 9. Inicializar conectividad inalámbrica WiFi (Core 0)
    wifi_manager_init();

    // 10. Inicializar gestor MQTT store-and-forward (mqtt_task en Core 0, Pri 3, 6144 B)
    ESP_ERROR_CHECK(mqtt_manager_init());

    // 11. Inicializar formateador de telemetría serial UART
    serial_telemetry_init();

    ESP_LOGI(TAG, "Módulos de hardware listos. Lanzando tareas FreeRTOS en Core 1...");

    BaseType_t ret;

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

    ret = xTaskCreatePinnedToCore(
        data_pipeline_task,
        "data_pipeline",
        6144,
        NULL,
        2,
        &s_pipeline_task_handle,
        1
    );
    configASSERT(ret == pdPASS);

    ESP_LOGI(TAG, ">>> SISTEMA OPERATIVO FREERTOS Y STORE-AND-FORWARD ACTIVOS EXITOSAMENTE <<<");
}
