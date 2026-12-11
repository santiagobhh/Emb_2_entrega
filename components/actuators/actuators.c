/**
 * @file actuators.c
 * @brief Implementación del driver modular de actuadores con Kick-Start y Soft-Start.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note Sincronización FreeRTOS:
 *   - s_act_mutex: Mutex que protege las variables s_blower_duty / s_motor_duty / s_ptc_duty
 *     del acceso concurrente entre la tarea de control FSM (escritura) y
 *     la tarea de telemetría / web server (lectura via actuators_get_duties).
 */

#include "actuators.h"
#include "config_pins.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "esp_log.h"

static const char *TAG = "ACTUADORES";

static uint8_t           s_blower_duty = 0;
static uint8_t           s_motor_duty  = 0;
static uint8_t           s_ptc_duty    = 0;

/** @brief Mutex FreeRTOS para acceso coherente a los duties de actuadores. */
static SemaphoreHandle_t s_act_mutex   = NULL;

esp_err_t actuators_init(void)
{
    ESP_LOGI(TAG, "Configurando hardware de potencia (Modo Restricción 10V / 7A)...");

    // Crear Mutex FreeRTOS para proteger los valores de duty de los actuadores
    if (s_act_mutex == NULL) {
        s_act_mutex = xSemaphoreCreateMutex();
        if (s_act_mutex == NULL) {
            ESP_LOGE(TAG, "ERROR: No se pudo crear el Mutex de actuadores.");
            return ESP_ERR_NO_MEM;
        }
    }

    // 1. Pines de habilitación del BTS7960 en nivel alto
    gpio_config_t en_cfg = {
        .pin_bit_mask = (1ULL << PIN_MOTOR_R_EN) | (1ULL << PIN_MOTOR_L_EN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&en_cfg);
    gpio_set_level(PIN_MOTOR_R_EN, 1);
    gpio_set_level(PIN_MOTOR_L_EN, 1);

    // 2. Temporizador y canal para Blower (1 kHz, 8 bits)
    ledc_timer_config_t timer_blower_cfg = {
        .speed_mode       = PWM_MODE,
        .timer_num        = TIMER_BLOWER,
        .duty_resolution  = PWM_DUTY_RES,
        .freq_hz          = FREQ_BLOWER_HZ,
        .clk_cfg          = LEDC_AUTO_CLK
    };
    ledc_timer_config(&timer_blower_cfg);

    ledc_channel_config_t ch_blower_cfg = {
        .speed_mode = PWM_MODE,
        .channel    = CH_BLOWER,
        .timer_sel  = TIMER_BLOWER,
        .intr_type  = LEDC_INTR_DISABLE,
        .gpio_num   = PIN_BLOWER,
        .duty       = 0,
        .hpoint     = 0
    };
    ledc_channel_config(&ch_blower_cfg);

    // 3. Temporizador y canales para Motor BTS7960 (1 kHz, 8 bits)
    ledc_timer_config_t timer_motor_cfg = {
        .speed_mode       = PWM_MODE,
        .timer_num        = TIMER_MOTOR,
        .duty_resolution  = PWM_DUTY_RES,
        .freq_hz          = FREQ_MOTOR_HZ,
        .clk_cfg          = LEDC_AUTO_CLK
    };
    ledc_timer_config(&timer_motor_cfg);

    ledc_channel_config_t ch_rpwm_cfg = {
        .speed_mode = PWM_MODE,
        .channel    = CH_MOTOR_RPWM,
        .timer_sel  = TIMER_MOTOR,
        .intr_type  = LEDC_INTR_DISABLE,
        .gpio_num   = PIN_MOTOR_RPWM,
        .duty       = 0,
        .hpoint     = 0
    };
    ledc_channel_config(&ch_rpwm_cfg);

    ledc_channel_config_t ch_lpwm_cfg = {
        .speed_mode = PWM_MODE,
        .channel    = CH_MOTOR_LPWM,
        .timer_sel  = TIMER_MOTOR,
        .intr_type  = LEDC_INTR_DISABLE,
        .gpio_num   = PIN_MOTOR_LPWM,
        .duty       = 0,
        .hpoint     = 0
    };
    ledc_channel_config(&ch_lpwm_cfg);

    // 4. Temporizador y canal para PTC (1 kHz, 8 bits)
    ledc_timer_config_t timer_ptc_cfg = {
        .speed_mode       = PWM_MODE,
        .timer_num        = TIMER_PTC,
        .duty_resolution  = PWM_DUTY_RES,
        .freq_hz          = FREQ_PTC_HZ,
        .clk_cfg          = LEDC_AUTO_CLK
    };
    ledc_timer_config(&timer_ptc_cfg);

    ledc_channel_config_t ch_ptc_cfg = {
        .speed_mode = PWM_MODE,
        .channel    = CH_PTC,
        .timer_sel  = TIMER_PTC,
        .intr_type  = LEDC_INTR_DISABLE,
        .gpio_num   = PIN_PTC,
        .duty       = 0,
        .hpoint     = 0
    };
    ledc_channel_config(&ch_ptc_cfg);

    all_actuators_stop();
    return ESP_OK;
}

void blower_set_power(uint8_t duty)
{
    ledc_set_duty(PWM_MODE, CH_BLOWER, duty);
    ledc_update_duty(PWM_MODE, CH_BLOWER);
    if (s_act_mutex != NULL && xSemaphoreTake(s_act_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        s_blower_duty = duty;
        xSemaphoreGive(s_act_mutex);
    } else {
        s_blower_duty = duty;
    }
}

void motor_set_speed(uint8_t duty)
{
    gpio_set_level(PIN_MOTOR_R_EN, 1);
    gpio_set_level(PIN_MOTOR_L_EN, 1);

    if (duty == 0) {
        ledc_set_duty(PWM_MODE, CH_MOTOR_RPWM, 0);
        ledc_update_duty(PWM_MODE, CH_MOTOR_RPWM);

        ledc_set_duty(PWM_MODE, CH_MOTOR_LPWM, 0);
        ledc_update_duty(PWM_MODE, CH_MOTOR_LPWM);

        if (s_act_mutex != NULL && xSemaphoreTake(s_act_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            s_motor_duty = 0;
            xSemaphoreGive(s_act_mutex);
        } else {
            s_motor_duty = 0;
        }
        return;
    }

    // Rotación antihoraria permanente a par pleno: RPWM = 0, LPWM modulando
    ledc_set_duty(PWM_MODE, CH_MOTOR_RPWM, 0);
    ledc_update_duty(PWM_MODE, CH_MOTOR_RPWM);

    ledc_set_duty(PWM_MODE, CH_MOTOR_LPWM, duty);
    ledc_update_duty(PWM_MODE, CH_MOTOR_LPWM);

    if (s_act_mutex != NULL && xSemaphoreTake(s_act_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        s_motor_duty = duty;
        xSemaphoreGive(s_act_mutex);
    } else {
        s_motor_duty = duty;
    }
}

bool ptc_set_power(uint8_t target_duty)
{
    if (target_duty > PTC_MAX_DUTY) {
        target_duty = PTC_MAX_DUTY;
    }

    ledc_set_duty(PWM_MODE, CH_PTC, target_duty);
    ledc_update_duty(PWM_MODE, CH_PTC);
    if (s_act_mutex != NULL && xSemaphoreTake(s_act_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
        s_ptc_duty = target_duty;
        xSemaphoreGive(s_act_mutex);
    } else {
        s_ptc_duty = target_duty;
    }
    return true;
}

void all_actuators_stop(void)
{
    ptc_set_power(0);
    motor_set_speed(0);
    blower_set_power(0);
    ESP_LOGI(TAG, "Todos los actuadores detenidos con éxito.");
}

void actuators_get_duties(uint8_t *blower_duty, uint8_t *motor_duty, uint8_t *ptc_duty)
{
    if (s_act_mutex != NULL && xSemaphoreTake(s_act_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
        if (blower_duty) *blower_duty = s_blower_duty;
        if (motor_duty)  *motor_duty  = s_motor_duty;
        if (ptc_duty)    *ptc_duty    = s_ptc_duty;
        xSemaphoreGive(s_act_mutex);
    } else {
        if (blower_duty) *blower_duty = s_blower_duty;
        if (motor_duty)  *motor_duty  = s_motor_duty;
        if (ptc_duty)    *ptc_duty    = s_ptc_duty;
    }
}
