/**
 * @file sdcard_logger.h
 * @brief Driver y sistema de archivos FATFS sobre SPI para registro en MicroSD.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 */

#ifndef SDCARD_LOGGER_H
#define SDCARD_LOGGER_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Monta el sistema de archivos FATFS en la tarjeta MicroSD sobre SPI2.
 * @return ESP_OK si la tarjeta fue montada con éxito.
 */
esp_err_t sdcard_logger_init(void);

/**
 * @brief Desmonta limpiamente (si había montaje previo) y vuelve a montar la MicroSD
 *        en SD_MOUNT_POINT (/sdcard). Seguro para reintentos periódicos tras extracción.
 * @return ESP_OK si el remontaje fue exitoso.
 */
esp_err_t sdcard_logger_remount(void);

/**
 * @brief Marca la MicroSD como no disponible (tras error de E/S en operación) y
 *        limpia el bit EVT_SD_OK del Event Group global.
 */
void sdcard_logger_mark_unmounted(void);

/**
 * @brief Adquiere el mutex compartido de acceso al sistema de archivos MicroSD.
 * @param[in] wait_ticks Tiempo máximo de espera.
 * @return true si el mutex fue adquirido.
 */
bool sdcard_logger_lock(TickType_t wait_ticks);

/**
 * @brief Libera el mutex compartido de acceso a la MicroSD.
 */
void sdcard_logger_unlock(void);

/**
 * @brief Registra un renglón de telemetría completa en formato CSV en /sdcard/tostion.csv.
 */
esp_err_t sdcard_logger_record(int elapsed_sec, const char *datetime, const char *state_name,
                              const char *mode_name, float temp_c,
                              int motor_pct, int blower_pct, int ptc_pct);

/**
 * @brief Retorna si la tarjeta MicroSD está montada y disponible para escritura.
 */
bool sdcard_logger_is_mounted(void);

/** @brief Identidad de la tarjeta montada a partir del CID. Requiere el mutex SD. */
uint64_t sdcard_logger_media_id_locked(void);

/**
 * @brief Retorna el total de renglones grabados durante la sesión.
 */
uint32_t sdcard_logger_get_count(void);

#ifdef __cplusplus
}
#endif

#endif // SDCARD_LOGGER_H
