/**
 * @file time_service.h
 * @brief Servicio de tiempo UTC desde el DS3231, con SNTP opcional.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note Política de tiempo:
 *   1. Formato interno único en todo el sistema: epoch UTC (segundos).
 *   2. El DS3231 guarda hora UTC. Si su hora inicial es inválida, puede ajustarse
 *      mediante la consola UART con RTC seguido del epoch UTC.
 *   3. El reloj del sistema se ajusta desde el DS3231 al arrancar y cada 10 min.
 *      SNTP se puede habilitar por separado para ensayos.
 *   4. La UI (OLED / terminal) y el CSV mantienen visualización en hora local
 *      mediante TZ_OFFSET_SEC (-18000 s = UTC-5 Colombia) sin modificar el RTC.
 */

#ifndef TIME_SERVICE_H
#define TIME_SERVICE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Desfase horario local respecto a UTC en segundos (Colombia = UTC-5 = -18000 s). */
#define TZ_OFFSET_SEC   (-18000)

/** @enum time_source_t
 *  @brief Fuente actual de sincronización del reloj del sistema.
 */
typedef enum {
    TIME_SRC_NONE = 0, ///< Sin hora válida (OSF activo / RTC ausente / sin SNTP)
    TIME_SRC_RTC,      ///< Hora restaurada o re-disciplinada desde DS3231 válido
    TIME_SRC_SNTP      ///< Hora sincronizada vía SNTP
} time_source_t;

/**
 * @brief Inicializa el servicio de tiempo: evalúa el RTC DS3231 y arranca time_svc_task.
 *        Llamar después de rtc_ds3231_init() y system_events_init().
 * @return ESP_OK si la inicialización fue correcta.
 */
esp_err_t time_service_init(void);

/**
 * @brief Retorna el tiempo actual del sistema en epoch UTC (segundos desde 1970-01-01).
 * @note  Lee el reloj del sistema en RAM (sin consultar el RTC por I2C).
 * @return Segundos epoch UTC, o 0 si EVT_TIME_VALID no está activo.
 */
int64_t time_service_now_utc(void);

/**
 * @brief Retorna la fuente de tiempo activa (TIME_SRC_NONE, TIME_SRC_RTC, TIME_SRC_SNTP).
 */
time_source_t time_service_source(void);

/**
 * @brief Retorna la etiqueta textual de la fuente para el contrato JSON ("none", "rtc", "sntp").
 */
const char *time_service_source_str(void);

/**
 * @brief Formatea la hora local (UTC + TZ_OFFSET_SEC) desde el reloj del sistema.
 *        Si no hay hora válida, escribe "----/--/-- --:--:--" y "--:--:--".
 * @param[out] out_datetime Opcional, mínimo 24 bytes ("YYYY/MM/DD HH:MM:SS").
 * @param[in]  dt_len       Tamaño del buffer out_datetime.
 * @param[out] out_time     Opcional, mínimo 12 bytes ("HH:MM:SS").
 * @param[in]  tm_len       Tamaño del buffer out_time.
 */
void time_service_format_local(char *out_datetime, size_t dt_len,
                               char *out_time, size_t tm_len);

/**
 * @brief Retorna el handle de time_svc_task para monitoreo de pila.
 */
TaskHandle_t time_service_get_task_handle(void);

#ifdef __cplusplus
}
#endif

#endif // TIME_SERVICE_H

