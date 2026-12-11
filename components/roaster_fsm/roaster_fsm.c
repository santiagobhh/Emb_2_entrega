/**
 * @file roaster_fsm.c
 * @brief Implementación de la máquina de estados, perfiles de tostión y seguridad térmica.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note Sincronización FreeRTOS:
 *   - s_fsm_mutex:    Mutex que protege todas las variables de estado y telemetría.
 *   - s_cmd_queue:    Cola Producer-Consumer (productores: MQTT, botones; consumidor: FSM).
 *   - s_emergency_sem: Semáforo binario que activa emergency_supervisor_task.
 *
 * @note Event Group (system_events):
 *   - EVT_ROASTING se activa al entrar en SYS_STATE_ROASTING y se borra al salir.
 *   - EVT_EMERGENCY se activa al disparar el corte térmico (nunca se borra automáticamente).
 */

#include "roaster_fsm.h"
#include "config_pins.h"
#include "actuators.h"
#include "sdcard_logger.h"
#include "wifi_manager.h"
#include "system_events.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "esp_log.h"

#include <string.h>

static const char *TAG = "ROASTER_FSM";

/* =========================================================================
 * Perfiles de modo de tueste
 * ========================================================================= */
static mode_profile_t s_mode_profiles[ROAST_MODE_COUNT] = {
    [ROAST_MODE_1_LOW]  = {
        .name = "BAJO",  .desc = "Clara (City)",
        .target_temp_c = 198.0f, .max_time_sec = 540,
        .ptc_duty = PTC_MAX_DUTY, .blower_duty = 120, .motor_duty = MOTOR_DUTY_MAX_POWER
    },
    [ROAST_MODE_2_MED]  = {
        .name = "MEDIO", .desc = "Media (Full City)",
        .target_temp_c = 208.0f, .max_time_sec = 660,
        .ptc_duty = PTC_MAX_DUTY, .blower_duty = 150, .motor_duty = MOTOR_DUTY_MAX_POWER
    },
    [ROAST_MODE_3_HIGH] = {
        .name = "ALTO",  .desc = "Oscura (Italian)",
        .target_temp_c = 218.0f, .max_time_sec = 780,
        .ptc_duty = PTC_MAX_DUTY, .blower_duty = 180, .motor_duty = MOTOR_DUTY_MAX_POWER
    },
    [ROAST_MODE_MANUAL] = {
        .name = "MANUAL", .desc = "Personalizado",
        .target_temp_c = 200.0f, .max_time_sec = 720,
        .ptc_duty = PTC_MAX_DUTY, .blower_duty = 150, .motor_duty = MOTOR_DUTY_MAX_POWER
    }
};

/* =========================================================================
 * Variables de estado (protegidas por s_fsm_mutex)
 * ========================================================================= */
static float        s_preheat_target_temp_c = PREHEAT_TARGET_TEMP_C;
static roast_mode_t s_current_mode          = ROAST_MODE_1_LOW;
static sys_state_t  s_system_state          = SYS_STATE_STANDBY;
static sys_state_t  s_state_before_pause    = SYS_STATE_STANDBY;

static int   s_elapsed_sec       = 0;
static int   s_cooldown_timer    = 0;
static int   s_tick_counter_20ms = 0;

static float s_real_temp_c    = 0.0f;
static bool  s_tc_connected   = false;
static TickType_t s_tc_sample_tick;
static float s_est_power_w    = 0.0f;
static float s_est_energy_kwh = 0.0f;
static char  s_datetime_str[24] = "----/--/-- --:--:--";

/* =========================================================================
 * Primitivas FreeRTOS
 * ========================================================================= */
static SemaphoreHandle_t s_fsm_mutex    = NULL;
static QueueHandle_t     s_cmd_queue    = NULL;
static SemaphoreHandle_t s_emergency_sem = NULL;
static roaster_state_observer_t s_state_observer;

static void set_state(sys_state_t state, bool mutex_held)
{
    if (state == s_system_state) return;
    s_system_state = state;
    if (s_state_observer) {
        bool fresh = mutex_held && s_tc_connected &&
                     xTaskGetTickCount() - s_tc_sample_tick <= pdMS_TO_TICKS(1000);
        s_state_observer(state, fresh ? s_real_temp_c : 0.0f, fresh);
    }
}

/* =========================================================================
 * Función interna: estimación de energía
 * ========================================================================= */
static void update_energy_estimation(float dt_sec)
{
    uint8_t blw = 0, mtr = 0, ptc = 0;
    actuators_get_duties(&blw, &mtr, &ptc);

    float p_ptc = ((float)ptc / (float)DUTY_LIMIT_10V) * 65.0f;
    float p_blw = ((float)blw / (float)DUTY_LIMIT_10V) * 12.0f;
    float p_mtr = (mtr > 0) ? 8.0f : 0.0f;

    s_est_power_w     = p_ptc + p_blw + p_mtr;
    s_est_energy_kwh += (s_est_power_w * dt_sec) / (3600.0f * 1000.0f);
}

/* =========================================================================
 * Inicialización
 * ========================================================================= */
esp_err_t roaster_fsm_init(roaster_state_observer_t state_observer)
{
    if (s_fsm_mutex == NULL) {
        s_fsm_mutex = xSemaphoreCreateMutex();
    }
    if (s_cmd_queue == NULL) {
        s_cmd_queue = xQueueCreate(10, sizeof(roaster_cmd_t));
    }
    if (s_emergency_sem == NULL) {
        s_emergency_sem = xSemaphoreCreateBinary();
    }

    s_state_observer = state_observer;
    s_current_mode   = ROAST_MODE_1_LOW;
    s_system_state   = SYS_STATE_STANDBY;
    s_elapsed_sec    = 0;
    s_cooldown_timer = 0;
    s_est_power_w    = 0.0f;
    s_est_energy_kwh = 0.0f;

    ESP_LOGI(TAG, "FSM inicializada (Cola, Mutex y Semáforo Binario creados).");
    return ESP_OK;
}

/* =========================================================================
 * Acciones de estado
 * ========================================================================= */
void roaster_fsm_start_preheat(void)
{
    if (xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        ESP_LOGI(TAG, ">>> INICIANDO PRECALENTAMIENTO (Objetivo: %.1f °C) <<<",
                 s_preheat_target_temp_c);
        set_state(SYS_STATE_PREHEATING, true);
        s_elapsed_sec  = 0;
        s_cooldown_timer = 0;
        if (s_emergency_sem != NULL) xSemaphoreTake(s_emergency_sem, 0);
        motor_set_speed(MOTOR_DUTY_MAX_POWER);
        blower_set_power(120);
        ptc_set_power(PTC_MAX_DUTY);
        xSemaphoreGive(s_fsm_mutex);
    }
}

void roaster_fsm_start_roast(void)
{
    if (xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        ESP_LOGI(TAG, ">>> INICIANDO TOSTIÓN DIRECTA EN MODO %d (%s) <<<",
                 s_current_mode + 1, s_mode_profiles[s_current_mode].name);
        set_state(SYS_STATE_ROASTING, true);
        s_elapsed_sec  = 0;
        s_cooldown_timer = 0;
        if (s_emergency_sem != NULL) xSemaphoreTake(s_emergency_sem, 0);
        motor_set_speed(s_mode_profiles[s_current_mode].motor_duty);
        blower_set_power(s_mode_profiles[s_current_mode].blower_duty);
        ptc_set_power(s_mode_profiles[s_current_mode].ptc_duty);
        xSemaphoreGive(s_fsm_mutex);

        // Notificar al Event Group: tostión activa
        EventGroupHandle_t eg = system_events_get();
        if (eg != NULL) xEventGroupSetBits(eg, EVT_ROASTING);
    }
}

void roaster_fsm_pause_resume(void)
{
    if (xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_system_state == SYS_STATE_ROASTING ||
            s_system_state == SYS_STATE_PREHEATING ||
            s_system_state == SYS_STATE_CHARGING) {
            s_state_before_pause = s_system_state;
            set_state(SYS_STATE_PAUSED, true);
            ptc_set_power(0);
            motor_set_speed(0);
            blower_set_power(0);
            ESP_LOGW(TAG, ">>> Secuencia PAUSADA en t=%d s <<<", s_elapsed_sec);
            // Tostión suspendida: borrar bit EVT_ROASTING
            EventGroupHandle_t eg = system_events_get();
            if (eg != NULL) xEventGroupClearBits(eg, EVT_ROASTING);
        } else if (s_system_state == SYS_STATE_PAUSED) {
            set_state(s_state_before_pause, true);
            ESP_LOGI(TAG, ">>> Secuencia REANUDADA <<<");
            if (s_system_state == SYS_STATE_PREHEATING) {
                motor_set_speed(MOTOR_DUTY_MAX_POWER);
                blower_set_power(120);
                ptc_set_power(PTC_MAX_DUTY);
            } else if (s_system_state == SYS_STATE_CHARGING) {
                motor_set_speed(MOTOR_DUTY_MAX_POWER);
                blower_set_power(75);
                ptc_set_power(60);
            } else { // ROASTING
                motor_set_speed(s_mode_profiles[s_current_mode].motor_duty);
                blower_set_power(s_mode_profiles[s_current_mode].blower_duty);
                ptc_set_power(s_mode_profiles[s_current_mode].ptc_duty);
                EventGroupHandle_t eg = system_events_get();
                if (eg != NULL) xEventGroupSetBits(eg, EVT_ROASTING);
            }
        }
        xSemaphoreGive(s_fsm_mutex);
    }
}

void roaster_fsm_stop(void)
{
    if (xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        EventGroupHandle_t eg = system_events_get();
        if (s_system_state == SYS_STATE_COOLDOWN ||
            s_system_state == SYS_STATE_EMERGENCY) {
            all_actuators_stop();
            set_state(SYS_STATE_STANDBY, true);
            s_elapsed_sec  = 0;
            s_cooldown_timer = 0;
            if (s_emergency_sem != NULL) xSemaphoreTake(s_emergency_sem, 0);
            if (eg != NULL) xEventGroupClearBits(eg, EVT_ROASTING | EVT_EMERGENCY);
            ESP_LOGI(TAG, ">>> Sistema restablecido a STANDBY <<<");
        } else {
            ESP_LOGW(TAG, ">>> Secuencia DETENIDA: Activando Enfriamiento Rápido <<<");
            ptc_set_power(0);
            set_state(SYS_STATE_COOLDOWN, true);
            s_cooldown_timer = COOLDOWN_DURATION_SEC;
            blower_set_power(255);
            motor_set_speed(MOTOR_DUTY_MAX_POWER);
            if (eg != NULL) xEventGroupClearBits(eg, EVT_ROASTING);
        }
        xSemaphoreGive(s_fsm_mutex);
    }
}

void roaster_fsm_cycle_mode(void)
{
    if (xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_current_mode = (roast_mode_t)((s_current_mode + 1) % 3);
        ESP_LOGI(TAG, ">>> MODO SELECCIONADO: Modo %d (%s) <<<",
                 s_current_mode + 1, s_mode_profiles[s_current_mode].name);
        if (s_system_state == SYS_STATE_ROASTING) {
            motor_set_speed(s_mode_profiles[s_current_mode].motor_duty);
            blower_set_power(s_mode_profiles[s_current_mode].blower_duty);
            ptc_set_power(s_mode_profiles[s_current_mode].ptc_duty);
        }
        xSemaphoreGive(s_fsm_mutex);
    }
}

void roaster_fsm_set_mode(roast_mode_t mode)
{
    if (mode >= ROAST_MODE_COUNT) return;
    if (xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_current_mode = mode;
        ESP_LOGI(TAG, ">>> Modo asignado a %d (%s) <<<",
                 s_current_mode + 1, s_mode_profiles[s_current_mode].name);
        if (s_system_state == SYS_STATE_ROASTING) {
            motor_set_speed(s_mode_profiles[s_current_mode].motor_duty);
            blower_set_power(s_mode_profiles[s_current_mode].blower_duty);
            ptc_set_power(s_mode_profiles[s_current_mode].ptc_duty);
        }
        xSemaphoreGive(s_fsm_mutex);
    }
}

static uint8_t ptc_duty_from_percent(int percent)
{
    if (percent > PTC_MAX_PERCENT) {
        return PTC_MAX_DUTY;
    }
    return (percent * 255) / 100;
}

void roaster_fsm_set_pwm(int ptc_pct, int blw_pct, int mtr_pct)
{
    if (xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_current_mode = ROAST_MODE_MANUAL;
        if (ptc_pct >= 0 && ptc_pct <= 100) {
            uint8_t d = ptc_duty_from_percent(ptc_pct);
            ptc_set_power(d);
            s_mode_profiles[ROAST_MODE_MANUAL].ptc_duty = d;
        }
        if (blw_pct >= 0 && blw_pct <= 100) {
            uint8_t d = (blw_pct * 255) / 100;
            blower_set_power(d);
            s_mode_profiles[ROAST_MODE_MANUAL].blower_duty = d;
        }
        if (mtr_pct >= 0 && mtr_pct <= 100) {
            uint8_t d = (mtr_pct * 255) / 100;
            motor_set_speed(d);
            s_mode_profiles[ROAST_MODE_MANUAL].motor_duty = d;
        }
        ESP_LOGI(TAG, ">>> Control PWM manual (PTC solicitado:%d%%, tope:%d%%, BLW:%d%%, MTR:%d%%) <<<",
                 ptc_pct, PTC_MAX_PERCENT, blw_pct, mtr_pct);
        xSemaphoreGive(s_fsm_mutex);
    }
}

/* =========================================================================
 * Despacho de comandos desde la cola
 * ========================================================================= */
static void roaster_fsm_execute_command(const roaster_cmd_t *cmd)
{
    if (cmd == NULL) return;
    ESP_LOGI(TAG, ">>> [COLA FREERTOS] Despachando comando tipo %d <<<", cmd->type);
    switch (cmd->type) {
        case ROASTER_CMD_START_PREHEAT:  roaster_fsm_start_preheat(); break;
        case ROASTER_CMD_START_ROAST:    roaster_fsm_start_roast();   break;
        case ROASTER_CMD_PAUSE_RESUME:   roaster_fsm_pause_resume();  break;
        case ROASTER_CMD_STOP:           roaster_fsm_stop();          break;
        case ROASTER_CMD_SET_MODE:       roaster_fsm_set_mode((roast_mode_t)cmd->mode); break;
        case ROASTER_CMD_CYCLE_MODE:     roaster_fsm_cycle_mode();    break;
        case ROASTER_CMD_SET_PWM:
            roaster_fsm_set_pwm(cmd->ptc_pct, cmd->blw_pct, cmd->mtr_pct); break;
        case ROASTER_CMD_CONFIG_MODE:
            roaster_fsm_configure_mode((roast_mode_t)cmd->mode, cmd->target_temp,
                                       cmd->max_time_sec, cmd->ptc_pct,
                                       cmd->blw_pct, cmd->mtr_pct);
            break;
        case ROASTER_CMD_CONFIG_PREHEAT:
            roaster_fsm_set_preheat_temp(cmd->preheat_temp); break;
    }
}

/* =========================================================================
 * Ciclo de control principal (llamado cada 20 ms desde roaster_control_task)
 * ========================================================================= */
void roaster_fsm_process_20ms(void)
{
    // 1. Consumir comandos pendientes de la cola (sin bloqueo)
    roaster_cmd_t cmd;
    while (s_cmd_queue != NULL && xQueueReceive(s_cmd_queue, &cmd, 0) == pdPASS) {
        roaster_fsm_execute_command(&cmd);
    }

    // 2. Lógica temporal bajo protección de mutex
    if (xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_tick_counter_20ms++;
        if (s_tick_counter_20ms >= 50) { // 50 × 20 ms = 1 s
            s_tick_counter_20ms = 0;
            update_energy_estimation(1.0f);

            if (s_system_state == SYS_STATE_PREHEATING) {
                s_elapsed_sec++;
                if (s_tc_connected && s_real_temp_c >= s_preheat_target_temp_c) {
                    ESP_LOGI(TAG, ">>> ¡PRECALENTADO LISTO (%.1f °C)! Cargar café y pulsar START <<<",
                             s_real_temp_c);
                    set_state(SYS_STATE_CHARGING, true);
                    ptc_set_power(60);
                    blower_set_power(75);
                    motor_set_speed(MOTOR_DUTY_MAX_POWER);
                }
            } else if (s_system_state == SYS_STATE_ROASTING) {
                s_elapsed_sec++;

                static uint8_t s_temp_target_confirm = 0;
                bool temp_reached = false;
                if (s_current_mode != ROAST_MODE_MANUAL && s_elapsed_sec >= 120) {
                    if (s_tc_connected &&
                        s_real_temp_c >= s_mode_profiles[s_current_mode].target_temp_c &&
                        s_real_temp_c <= 250.0f) {
                        if (s_temp_target_confirm < 255) s_temp_target_confirm++;
                        if (s_temp_target_confirm >= 5) temp_reached = true;
                    } else {
                        s_temp_target_confirm = 0;
                    }
                } else {
                    s_temp_target_confirm = 0;
                }

                bool time_reached = (s_mode_profiles[s_current_mode].max_time_sec > 0 &&
                                     s_elapsed_sec >= s_mode_profiles[s_current_mode].max_time_sec);

                if (temp_reached || time_reached) {
                    if (temp_reached) {
                        ESP_LOGI(TAG, ">>> ¡TOSTIÓN COMPLETADA POR TEMPERATURA! (%.1f °C, t=%d s) <<<",
                                 s_real_temp_c, s_elapsed_sec);
                    } else {
                        ESP_LOGI(TAG, ">>> ¡TOSTIÓN COMPLETADA POR TIEMPO MÁXIMO! (%d s) <<<",
                                 s_elapsed_sec);
                    }
                    ptc_set_power(0);
                    set_state(SYS_STATE_COOLDOWN, true);
                    s_cooldown_timer = COOLDOWN_DURATION_SEC;
                    blower_set_power(255);
                    motor_set_speed(MOTOR_DUTY_MAX_POWER);
                    EventGroupHandle_t eg = system_events_get();
                    if (eg != NULL) xEventGroupClearBits(eg, EVT_ROASTING);
                }
            } else if (s_system_state == SYS_STATE_COOLDOWN) {
                s_cooldown_timer--;
                if (s_cooldown_timer <= 0) {
                    all_actuators_stop();
                    set_state(SYS_STATE_STANDBY, true);
                    s_elapsed_sec  = 0;
                    ESP_LOGI(TAG, ">>> Enfriamiento concluido. Sistema en STANDBY <<<");
                }
            }
        }
        xSemaphoreGive(s_fsm_mutex);
    }
}

/* =========================================================================
 * Telemetría (snapshot protegido por mutex — sin llamadas externas dentro)
 * ========================================================================= */
void roaster_fsm_get_telemetry(roaster_telemetry_t *t)
{
    if (t == NULL) return;

    // ── 1. Captura instantánea bajo mutex ──
    sys_state_t  snap_state;
    roast_mode_t snap_mode;
    float snap_temp_c, snap_preheat_tgt, snap_power_w, snap_energy_kwh;
    bool  snap_tc_conn, snap_emergency;
    bool  snapshot_valid = false, snap_tc_fresh = false;
    mode_profile_t profiles[ROAST_MODE_COUNT] = {0};
    int   snap_elapsed_sec, snap_cooldown_sec = 0;
    sys_state_t state_before_pause = SYS_STATE_STANDBY;
    char  snap_datetime[24];

    if (s_fsm_mutex != NULL && xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        snap_state       = s_system_state;
        state_before_pause = s_state_before_pause;
        snap_mode        = s_current_mode;
        snap_temp_c      = s_real_temp_c;
        snap_tc_conn     = s_tc_connected;
        snap_preheat_tgt = s_preheat_target_temp_c;
        snap_power_w     = s_est_power_w;
        snap_energy_kwh  = s_est_energy_kwh;
        snap_elapsed_sec = s_elapsed_sec;
        snap_cooldown_sec = s_cooldown_timer;
        TickType_t tick = xTaskGetTickCount();
        snap_tc_fresh    = snap_tc_conn && (tick - s_tc_sample_tick <= pdMS_TO_TICKS(1000));
        memcpy(profiles, s_mode_profiles, sizeof(profiles));
        snapshot_valid   = true;
        snap_emergency   = (s_system_state == SYS_STATE_EMERGENCY ||
                            s_real_temp_c >= EMERGENCY_TEMP_CUTOFF_C);
        strncpy(snap_datetime, s_datetime_str, sizeof(snap_datetime) - 1);
        snap_datetime[sizeof(snap_datetime) - 1] = '\0';
        xSemaphoreGive(s_fsm_mutex);
    } else {
        snap_state = SYS_STATE_STANDBY; snap_mode = ROAST_MODE_1_LOW;
        snap_temp_c = 0.0f; snap_tc_conn = false; snap_preheat_tgt = PREHEAT_TARGET_TEMP_C;
        snap_power_w = 0.0f; snap_energy_kwh = 0.0f; snap_elapsed_sec = 0;
        snap_emergency = false;
        strncpy(snap_datetime, "----/--/-- --:--:--", sizeof(snap_datetime));
    }

    // ── 2. Mapeo de estado ──
    const char *state_str = "STANDBY", *state_desc = "Esperando inicio";
    int step_idx = 0;
    switch (snap_state) {
        case SYS_STATE_STANDBY:    state_str = "STANDBY";    state_desc = "Esperando inicio";                    step_idx = 0; break;
        case SYS_STATE_PREHEATING: state_str = "PREHEATING"; state_desc = "Precalentando cámara a 185 °C";      step_idx = 1; break;
        case SYS_STATE_CHARGING:   state_str = "CHARGING";   state_desc = "Cámara lista. Cargar grano";         step_idx = 1; break;
        case SYS_STATE_ROASTING:   state_str = "ROASTING";   state_desc = "Tostión activa en marcha";           step_idx = 2; break;
        case SYS_STATE_PAUSED:     state_str = "PAUSED";     state_desc = "Secuencia en pausa";                 step_idx = 2; break;
        case SYS_STATE_COOLDOWN:   state_str = "COOLDOWN";   state_desc = "Enfriamiento rápido activo";         step_idx = 3; break;
        case SYS_STATE_EMERGENCY:  state_str = "EMERGENCY";  state_desc = "¡Corte por sobretemperatura!";       step_idx = 3; break;
    }

    float tgt      = profiles[snap_mode].target_temp_c;
    int   cfg_time = profiles[snap_mode].max_time_sec;
    sys_state_t timing_state = snap_state == SYS_STATE_PAUSED ? state_before_pause : snap_state;
    if (timing_state == SYS_STATE_PREHEATING || timing_state == SYS_STATE_CHARGING) {
        // 600 s es la referencia de interfaz existente. La fase termina por temperatura.
        tgt = snap_preheat_tgt;
        cfg_time = 600;
        step_idx = 1;
    }

    uint8_t blw = 0, mtr = 0, ptc = 0;
    actuators_get_duties(&blw, &mtr, &ptc);

    // ── 3. Buffer estático para rtc_time ──
    static char s_rtc_buf[24];
    strncpy(s_rtc_buf, snap_datetime, sizeof(s_rtc_buf) - 1);
    s_rtc_buf[sizeof(s_rtc_buf) - 1] = '\0';

    // ── 4. Relleno de la estructura ──
    t->state_str          = state_str;
    t->state_desc         = state_desc;
    t->step_index         = step_idx;
    t->mode               = (int)snap_mode;
    t->mode_name          = snapshot_valid ? profiles[snap_mode].desc : "";
    t->temp_actual        = snap_temp_c;
    t->temp_target        = tgt;
    t->preheat_target     = snap_preheat_tgt;
    t->time_config_sec    = cfg_time;
    t->time_elapsed_sec   = snap_elapsed_sec;
    t->time_remaining_sec = (cfg_time > snap_elapsed_sec) ? (cfg_time - snap_elapsed_sec) : 0;
    t->cooldown_remaining_sec = snap_cooldown_sec;
    t->power_w            = snap_power_w;
    t->energy_kwh         = snap_energy_kwh;
    t->pwm_ptc            = (ptc * 100) / 255;
    t->pwm_blw            = (blw * 100) / 255;
    t->pwm_mtr            = (mtr * 100) / 255;
    t->duty_ptc           = ptc;
    t->duty_blw           = blw;
    t->duty_mtr           = mtr;
    t->tc_connected       = snap_tc_conn;
    t->tc_sample_fresh    = snap_tc_fresh;
    t->snapshot_valid     = snapshot_valid;
    t->emergency          = snap_emergency;
    t->rtc_time           = s_rtc_buf;

    for (int i = 0; i < ROAST_MODE_COUNT; i++) {
        t->m_temp[i] = profiles[i].target_temp_c;
        t->m_time[i] = profiles[i].max_time_sec;
        t->m_ptc[i]  = (profiles[i].ptc_duty    * 100) / 255;
        t->m_blw[i]  = (profiles[i].blower_duty * 100) / 255;
        t->m_mtr[i]  = (profiles[i].motor_duty  * 100) / 255;
    }

    // ── 5. Llamadas a drivers externos FUERA del mutex ──
    t->sd_ok       = sdcard_logger_is_mounted();

    static char ip_buf[24];
    if (wifi_manager_is_sta_connected()) {
        wifi_manager_get_sta_ip(ip_buf, sizeof(ip_buf));
        t->wifi_connected = true;
    } else {
        wifi_manager_get_ap_ip(ip_buf, sizeof(ip_buf));
        t->wifi_connected = false;
    }
    t->wifi_ip = ip_buf;
}

/* =========================================================================
 * Configuración dinámica de perfiles
 * ========================================================================= */
esp_err_t roaster_fsm_configure_mode(roast_mode_t mode, float target_temp,
                                     int max_time_sec, int ptc_pct,
                                     int blw_pct, int mtr_pct)
{
    if (mode >= ROAST_MODE_COUNT) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (target_temp >= 80.0f && target_temp <= 224.0f)
            s_mode_profiles[mode].target_temp_c = target_temp;
        if (max_time_sec >= 30 && max_time_sec <= 3600)
            s_mode_profiles[mode].max_time_sec = max_time_sec;
        if (ptc_pct >= 0 && ptc_pct <= 100)
            s_mode_profiles[mode].ptc_duty    = ptc_duty_from_percent(ptc_pct);
        if (blw_pct >= 0 && blw_pct <= 100)
            s_mode_profiles[mode].blower_duty = (blw_pct * 255) / 100;
        if (mtr_pct >= 0 && mtr_pct <= 100)
            s_mode_profiles[mode].motor_duty  = (mtr_pct * 255) / 100;

        ESP_LOGI(TAG, ">>> Perfil %d reconfigurado: Temp=%.1f C, t=%d s <<<",
                 mode + 1, s_mode_profiles[mode].target_temp_c,
                 s_mode_profiles[mode].max_time_sec);

        if (s_current_mode == mode && s_system_state == SYS_STATE_ROASTING) {
            ptc_set_power(s_mode_profiles[mode].ptc_duty);
            blower_set_power(s_mode_profiles[mode].blower_duty);
            motor_set_speed(s_mode_profiles[mode].motor_duty);
        }
        xSemaphoreGive(s_fsm_mutex);
        return ESP_OK;
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t roaster_fsm_set_preheat_temp(float temp_c)
{
    if (temp_c < 80.0f || temp_c > 220.0f) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        s_preheat_target_temp_c = temp_c;
        ESP_LOGI(TAG, ">>> Temperatura de precalentamiento → %.1f °C <<<", temp_c);
        xSemaphoreGive(s_fsm_mutex);
        return ESP_OK;
    }
    return ESP_ERR_TIMEOUT;
}

float roaster_fsm_get_preheat_temp(void) { return s_preheat_target_temp_c; }

/* =========================================================================
 * Interfaz de cola: productores externos
 * ========================================================================= */
void roaster_fsm_handle_command(const roaster_cmd_t *cmd)
{
    if (cmd == NULL) return;
    roaster_fsm_post_command(cmd, pdMS_TO_TICKS(100));
}

QueueHandle_t roaster_fsm_get_cmd_queue(void)      { return s_cmd_queue;     }
SemaphoreHandle_t roaster_fsm_get_telemetry_mutex(void) { return s_fsm_mutex; }
SemaphoreHandle_t roaster_fsm_get_emergency_sem(void)   { return s_emergency_sem; }

esp_err_t roaster_fsm_post_command(const roaster_cmd_t *cmd, TickType_t wait_ticks)
{
    if (s_cmd_queue == NULL || cmd == NULL) return ESP_ERR_INVALID_STATE;
    if (xQueueSend(s_cmd_queue, cmd, wait_ticks) == pdPASS) return ESP_OK;
    ESP_LOGW(TAG, "Cola de comandos llena — comando descartado.");
    return ESP_ERR_TIMEOUT;
}

/* =========================================================================
 * Emergencia térmica
 * ========================================================================= */
void roaster_fsm_trigger_emergency(void)
{
    if (s_emergency_sem != NULL) {
        xSemaphoreGive(s_emergency_sem);
    }
    // Activar bit en el Event Group para que mqtt_task lo detecte
    EventGroupHandle_t eg = system_events_get();
    if (eg != NULL) xEventGroupSetBits(eg, EVT_EMERGENCY);
}

void roaster_fsm_set_emergency_state(void)
{
    if (s_fsm_mutex != NULL && xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        set_state(SYS_STATE_EMERGENCY, true);
        xSemaphoreGive(s_fsm_mutex);
    } else {
        set_state(SYS_STATE_EMERGENCY, false);
    }
}

/* =========================================================================
 * Actualización de variables desde tareas de sensores
 * ========================================================================= */
void roaster_fsm_update_temperature(float temp_c, bool tc_connected)
{
    if (s_fsm_mutex != NULL && xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_real_temp_c  = temp_c;
        s_tc_connected = tc_connected;
        s_tc_sample_tick = xTaskGetTickCount();
        xSemaphoreGive(s_fsm_mutex);
    } else {
        s_real_temp_c  = temp_c;
        s_tc_connected = tc_connected;
    }
}

void roaster_fsm_update_datetime(const char *datetime)
{
    if (datetime && s_fsm_mutex != NULL && xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        strncpy(s_datetime_str, datetime, sizeof(s_datetime_str) - 1);
        s_datetime_str[sizeof(s_datetime_str) - 1] = '\0';
        xSemaphoreGive(s_fsm_mutex);
    }
}

sys_state_t roaster_fsm_get_state(void)
{
    sys_state_t st;
    if (s_fsm_mutex != NULL && xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        st = s_system_state;
        xSemaphoreGive(s_fsm_mutex);
    } else { st = s_system_state; }
    return st;
}

roast_mode_t roaster_fsm_get_current_mode(void)
{
    roast_mode_t m;
    if (s_fsm_mutex != NULL && xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        m = s_current_mode;
        xSemaphoreGive(s_fsm_mutex);
    } else { m = s_current_mode; }
    return m;
}

float roaster_fsm_get_real_temp(void)
{
    float t;
    if (s_fsm_mutex != NULL && xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        t = s_real_temp_c;
        xSemaphoreGive(s_fsm_mutex);
    } else { t = s_real_temp_c; }
    return t;
}

bool roaster_fsm_is_tc_connected(void)
{
    bool c;
    if (s_fsm_mutex != NULL && xSemaphoreTake(s_fsm_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        c = s_tc_connected;
        xSemaphoreGive(s_fsm_mutex);
    } else { c = s_tc_connected; }
    return c;
}
