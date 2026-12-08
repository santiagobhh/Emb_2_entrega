/**
 * @file rtc_ds3231.h
 * @brief Driver I2C para el reloj en tiempo real de alta precisión RTC DS3231.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note El DS3231 almacena siempre tiempo en UTC (formato 24 h).
 *       Incluye validación de rango plausible y verificación/borrado del flag OSF
 *       (Oscillator Stop Flag, registro 0x0F bit 7).
 */

#ifndef RTC_DS3231_H
#define RTC_DS3231_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Sondea e inicializa el dispositivo RTC DS3231 en la dirección 0x68.
 * @return ESP_OK si el RTC fue detectado en el bus I2C.
 */
esp_err_t rtc_ds3231_init(void);

/**
 * @brief Lee la fecha, hora y temperatura interna del RTC DS3231 en formato texto.
 * @param[out] out_datetime Cadena formateada "YYYY/MM/DD HH:MM:SS" (mínimo 24 bytes).
 * @param[out] out_time Cadena formateada "HH:MM:SS" (mínimo 12 bytes).
 * @param[out] out_temp Puntero opcional para retornar la temperatura interna en °C.
 * @return ESP_OK si la lectura I2C fue exitosa.
 */
esp_err_t rtc_ds3231_read(char *out_datetime, char *out_time, float *out_temp);

/**
 * @brief Lee la fecha/hora UTC del DS3231, valida rango plausible y lee el flag OSF.
 * @param[out] out_tm Estructura struct tm (en UTC) si la fecha/hora es válida.
 * @param[out] out_osf_set true si el bit 7 (OSF) del registro 0x0F está activo.
 * @return ESP_OK si la lectura I2C fue exitosa y los valores están en rango plausible;
 *         ESP_ERR_INVALID_RESPONSE si los campos BCD están fuera de rango.
 */
esp_err_t rtc_ds3231_read_utc(struct tm *out_tm, bool *out_osf_set);

/**
 * @brief Programa el RTC DS3231 con la fecha y hora UTC (modo 24 horas).
 * @note  No borra el flag OSF automáticamente; llamar a rtc_ds3231_clear_osf()
 *        únicamente después de confirmar que esta escritura devolvió ESP_OK.
 * @param[in] utc_tm Puntero a estructura struct tm en UTC.
 * @return ESP_OK si la escritura I2C fue exitosa.
 */
esp_err_t rtc_ds3231_write_utc(const struct tm *utc_tm);

/**
 * @brief Limpia el bit OSF (bit 7) del registro de estado 0x0F del DS3231.
 * @return ESP_OK si la operación I2C fue exitosa.
 */
esp_err_t rtc_ds3231_clear_osf(void);

/**
 * @brief Retorna si el reloj RTC DS3231 está disponible y operativo.
 */
bool rtc_ds3231_is_available(void);

/** @brief Lee OSF y la temperatura interna en °C independientemente de la fecha. */
esp_err_t rtc_ds3231_read_diagnostics(bool *out_osf, float *out_temp_c);

#ifdef __cplusplus
}
#endif

#endif // RTC_DS3231_H
