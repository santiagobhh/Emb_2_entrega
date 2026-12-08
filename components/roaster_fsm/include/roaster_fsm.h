/**
 * @file roaster_fsm.h
 * @brief Máquina de estados finitos (FSM), perfiles térmicos y tipos de comandos/telemetría.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note Administra los 3 modos de tueste, precalentamiento a 185 °C,
 *       corte de seguridad absoluto a EMERGENCY_TEMP_CUTOFF_C y telemetría FreeRTOS.
 *       Los tipos roaster_cmd_t y roaster_telemetry_t son los únicos puntos de
 *       intercambio con otros componentes (MQTT, botones, OLED).
 */

#ifndef ROASTER_FSM_H
#define ROASTER_FSM_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Tipos de comandos de control (antes WEB_CMD_*)
 * ========================================================================= */

/**
 * @enum roaster_cmd_type_t
 * @brief Tipos de comando que la FSM acepta desde cualquier fuente
 *        (botones, MQTT, serie). Independiente de la capa de transporte.
 */
typedef enum {
    ROASTER_CMD_START_PREHEAT = 0, ///< Iniciar precalentamiento de la cámara
    ROASTER_CMD_START_ROAST,       ///< Iniciar tostión directa
    ROASTER_CMD_PAUSE_RESUME,      ///< Alternar pausa / reanudación
    ROASTER_CMD_STOP,              ///< Detener y activar enfriamiento
    ROASTER_CMD_SET_MODE,          ///< Seleccionar modo específico (campo mode)
    ROASTER_CMD_CYCLE_MODE,        ///< Avanzar al siguiente modo (1→2→3)
    ROASTER_CMD_SET_PWM,           ///< Control manual de PWM (ptc_pct, blw_pct, mtr_pct)
    ROASTER_CMD_CONFIG_MODE,       ///< Reconfigurar perfil de modo (temp, tiempo, PWM)
    ROASTER_CMD_CONFIG_PREHEAT,    ///< Cambiar temperatura objetivo de precalentamiento
} roaster_cmd_type_t;

/**
 * @struct roaster_cmd_t
 * @brief Comando de control enviado a la cola de la FSM.
 */
typedef struct {
    roaster_cmd_type_t type;
    int   mode;          ///< 0=Bajo, 1=Medio, 2=Alto, 3=Manual (ROASTER_CMD_SET_MODE / CONFIG_MODE)
    int   ptc_pct;       ///< 0..100 % (ROASTER_CMD_SET_PWM / CONFIG_MODE)
    int   blw_pct;       ///< 0..100 %
    int   mtr_pct;       ///< 0..100 %
    float target_temp;   ///< °C (ROASTER_CMD_CONFIG_MODE)
    int   max_time_sec;  ///< Segundos (ROASTER_CMD_CONFIG_MODE)
    float preheat_temp;  ///< °C (ROASTER_CMD_CONFIG_PREHEAT)
} roaster_cmd_t;

/* =========================================================================
 * Telemetría del sistema (antes web_telemetry_t)
 * ========================================================================= */

/**
 * @struct roaster_telemetry_t
 * @brief Snapshot de telemetría completa del sistema. Obtenido siempre con
 *        roaster_fsm_get_telemetry() que toma el mutex internamente.
 */
typedef struct {
    const char *state_str;      ///< "STANDBY", "PREHEATING", "CHARGING", "ROASTING", "PAUSED", "COOLDOWN", "EMERGENCY"
    const char *state_desc;     ///< Descripción larga del estado actual
    int   step_index;           ///< 0=Listo, 1=Precal, 2=Tostión, 3=Enfriamiento
    int   mode;                 ///< 0..3
    const char *mode_name;      ///< "Tostión 1 (Bajo)", etc.
    float temp_actual;          ///< MAX6675 °C
    float temp_target;          ///< Temperatura objetivo del modo activo
    float preheat_target;       ///< Temperatura objetivo de precalentamiento
    int   time_config_sec;      ///< Tiempo total configurado (s)
    int   time_remaining_sec;   ///< Tiempo restante (s)
    int   cooldown_remaining_sec; ///< Cuenta regresiva de enfriamiento (s)
    int   time_elapsed_sec;     ///< Tiempo transcurrido (s)
    float power_w;              ///< Potencia instantánea estimada (W)
    float energy_kwh;           ///< Energía acumulada estimada (kWh)
    int   pwm_ptc;              ///< PTC % (0..100)
    int   pwm_blw;              ///< Blower % (0..100)
    int   pwm_mtr;              ///< Motor % (0..100)
    uint8_t duty_ptc, duty_blw, duty_mtr; ///< PWM reportado por el driver, escala 0..255
    bool  sd_ok;                ///< MicroSD disponible
    bool  tc_connected;         ///< Termocupla MAX6675 conectada
    bool  tc_sample_fresh;      ///< Adquisición reciente para la telemetría MQTT
    bool  snapshot_valid;       ///< Datos de la FSM obtenidos bajo mutex
    bool  emergency;            ///< Corte de seguridad activo
    const char *wifi_ip;        ///< Dirección IP activa
    bool  wifi_connected;       ///< Conexión STA activa al router
    const char *rtc_time;       ///< Fecha y hora del RTC DS3231

    /** Parámetros de los 4 perfiles configurados */
    float m_temp[4];
    int   m_time[4];
    int   m_ptc[4];
    int   m_blw[4];
    int   m_mtr[4];
} roaster_telemetry_t;

/* =========================================================================
 * Enumeraciones internas de la FSM
 * ========================================================================= */

/** @enum roast_mode_t */
typedef enum {
    ROAST_MODE_1_LOW  = 0, ///< Tostión Baja  (City)   → 198 °C / 9:00 min
    ROAST_MODE_2_MED  = 1, ///< Tostión Media (Full City) → 208 °C / 11:00 min
    ROAST_MODE_3_HIGH = 2, ///< Tostión Alta  (Italian) → 218 °C / 13:00 min
    ROAST_MODE_MANUAL = 3, ///< Manual: configuración libre de PWM
    ROAST_MODE_COUNT  = 4
} roast_mode_t;

/** @enum sys_state_t */
typedef enum {
    SYS_STATE_STANDBY    = 0, ///< Reposo: listo para iniciar
    SYS_STATE_PREHEATING,     ///< Precalentamiento de la cámara
    SYS_STATE_CHARGING,       ///< Cámara precalentada, listo para cargar grano
    SYS_STATE_ROASTING,       ///< Tostión activa aplicando perfil térmico
    SYS_STATE_PAUSED,         ///< Pausa: actuadores detenidos y cronómetro congelado
    SYS_STATE_COOLDOWN,       ///< Enfriamiento rápido de seguridad
    SYS_STATE_EMERGENCY,      ///< Corte irrevocable por sobretemperatura
} sys_state_t;

/** Observador de transición. Se ejecuta en la tarea de control y no debe bloquear. */
typedef void (*roaster_state_observer_t)(sys_state_t state, float temp_c, bool tc_fresh);

/** @struct mode_profile_t */
typedef struct {
    const char *name;      ///< Nombre corto ("BAJO", "MEDIO", "ALTO", "MANUAL")
    const char *desc;      ///< Descripción sensorial
    float target_temp_c;   ///< Temperatura de descarga
    int   max_time_sec;    ///< Tiempo máximo del ciclo
    uint8_t ptc_duty;      ///< Duty PWM del calefactor PTC (0..255)
    uint8_t blower_duty;   ///< Duty PWM del soplador centrífugo
    uint8_t motor_duty;    ///< Duty PWM del motorreductor
} mode_profile_t;

/* =========================================================================
 * API de la FSM
 * ========================================================================= */

/** @brief Inicializa la FSM, cola de comandos, mutex y semáforo de emergencia. */
esp_err_t roaster_fsm_init(roaster_state_observer_t state_observer);

/** @brief Inicia el precalentamiento de la cámara hacia PREHEAT_TARGET_TEMP_C. */
void roaster_fsm_start_preheat(void);

/** @brief Inicia la fase de tostión activa según el modo configurado. */
void roaster_fsm_start_roast(void);

/** @brief Alterna entre pausa y reanudación del proceso. */
void roaster_fsm_pause_resume(void);

/** @brief Detiene el ciclo y entra en enfriamiento forzado. */
void roaster_fsm_stop(void);

/** @brief Avanza cíclicamente de modo (Modo 1 → 2 → 3). */
void roaster_fsm_cycle_mode(void);

/** @brief Establece un modo específico (0..3). */
void roaster_fsm_set_mode(roast_mode_t mode);

/** @brief Ajusta los ciclos de trabajo PWM en modo manual (0..100 %). */
void roaster_fsm_set_pwm(int ptc_pct, int blw_pct, int mtr_pct);

/** @brief Ejecuta el ciclo de supervisión en tiempo real (invocar a 20 ms). */
void roaster_fsm_process_20ms(void);

/** @brief Obtiene un snapshot de telemetría completa (protegido por mutex). */
void roaster_fsm_get_telemetry(roaster_telemetry_t *t);

/** @brief Reconfigura dinámicamente los parámetros de un perfil de tueste. */
esp_err_t roaster_fsm_configure_mode(roast_mode_t mode, float target_temp,
                                     int max_time_sec, int ptc_pct,
                                     int blw_pct, int mtr_pct);

/** @brief Cambia la temperatura objetivo del precalentamiento. */
esp_err_t roaster_fsm_set_preheat_temp(float temp_c);

/** @brief Obtiene la temperatura objetivo de precalentamiento configurada. */
float roaster_fsm_get_preheat_temp(void);

/** @brief Envía un comando a la cola de control (productores: MQTT, botones). */
esp_err_t roaster_fsm_post_command(const roaster_cmd_t *cmd, TickType_t wait_ticks);

/**
 * @brief Despacha un comando hacia la cola FreeRTOS (callback genérico).
 *        Renombrado desde roaster_fsm_handle_web_command.
 */
void roaster_fsm_handle_command(const roaster_cmd_t *cmd);

/** @brief Obtiene el handle de la cola de comandos FreeRTOS. */
QueueHandle_t roaster_fsm_get_cmd_queue(void);

/** @brief Obtiene el mutex de telemetría FreeRTOS. */
SemaphoreHandle_t roaster_fsm_get_telemetry_mutex(void);

/** @brief Obtiene el semáforo binario de emergencia FreeRTOS. */
SemaphoreHandle_t roaster_fsm_get_emergency_sem(void);

/** @brief Libera el semáforo binario de emergencia (desde sensor_task). */
void roaster_fsm_trigger_emergency(void);

/** @brief Fija el estado de emergencia en la FSM (desde emergency_task). */
void roaster_fsm_set_emergency_state(void);

/** @brief Actualiza la temperatura de la termocupla (protegido por mutex). */
void roaster_fsm_update_temperature(float temp_c, bool tc_connected);

/** @brief Actualiza el indicador de fecha y hora local bajo el mutex. */
void roaster_fsm_update_datetime(const char *datetime);

/** @brief Obtiene el estado actual de la FSM. */
sys_state_t roaster_fsm_get_state(void);

/** @brief Obtiene el modo de tueste actualmente seleccionado. */
roast_mode_t roaster_fsm_get_current_mode(void);

/** @brief Obtiene la temperatura real actual (°C). */
float roaster_fsm_get_real_temp(void);

/** @brief Obtiene el estado de conexión de la termocupla. */
bool roaster_fsm_is_tc_connected(void);

#ifdef __cplusplus
}
#endif

#endif // ROASTER_FSM_H
