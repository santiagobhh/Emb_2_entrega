/**
 * @file sdcard_logger.c
 * @brief Implementación del logger en tarjeta MicroSD usando VFS FATFS sobre SPI.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 */

#include <stdio.h>
#include <string.h>
#include "sdcard_logger.h"
#include "spi_bus_manager.h"
#include "config_pins.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdspi_host.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "system_events.h"

static const char *TAG = "SD_LOGGER";
static const int SD_SPI_MAX_FREQ_KHZ = 1000;
static sdmmc_card_t *s_sd_card       = NULL;
static _Atomic bool s_sd_mounted     = false;
static uint32_t      s_records_count = 0;
static SemaphoreHandle_t s_sd_mutex  = NULL;

static esp_err_t mount_internal(void)
{
    if (spi_bus_manager_init() != ESP_OK) {
        ESP_LOGW(TAG, "No se pudo asegurar bus SPI para MicroSD.");
        return ESP_FAIL;
    }

    // Si existía un montaje previo (ej. extracción en caliente), desmontar antes de remontar
    if (s_sd_card != NULL) {
        esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_sd_card);
        s_sd_card = NULL;
    }
    s_sd_mounted = false;

    esp_vfs_fat_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files              = 6,
        .allocation_unit_size   = 16 * 1024,
    };

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = spi_bus_manager_get_host();
    // ESP-IDF vuelve a leer el SCR después de subir el reloj. Limitarlo
    // conserva el ajuste de velocidad validado con el módulo MicroSD.
    host.max_freq_khz = SD_SPI_MAX_FREQ_KHZ;

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = PIN_SD_CS;
    slot_config.host_id = spi_bus_manager_get_host();

    esp_err_t ret = esp_vfs_fat_sdspi_mount(SD_MOUNT_POINT, &host, &slot_config, &mount_cfg, &s_sd_card);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "[SD] Falló el montaje (CS GPIO %d, SPI máx. %d kHz): %s",
                 PIN_SD_CS, host.max_freq_khz, esp_err_to_name(ret));
        s_sd_mounted = false;
        s_sd_card = NULL;
        EventGroupHandle_t eg = system_events_get();
        if (eg != NULL) xEventGroupClearBits(eg, EVT_SD_OK);
        return ret;
    }

    s_sd_mounted = true;
    EventGroupHandle_t eg = system_events_get();
    if (eg != NULL) xEventGroupSetBits(eg, EVT_SD_OK);
    return ESP_OK;
}

esp_err_t sdcard_logger_init(void)
{
    if (s_sd_mutex == NULL) {
        s_sd_mutex = xSemaphoreCreateMutex();
    }

    ESP_LOGI(TAG, "Montando FATFS en MicroSD (CS GPIO %d, SPI máx. %d kHz)...",
             PIN_SD_CS, SD_SPI_MAX_FREQ_KHZ);

    esp_err_t ret = mount_internal();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "[SD] MicroSD no montada. Continuando con buffer en RAM.");
        return ret;
    }

    ESP_LOGI(TAG, ">>> TARJETA MICROSD MONTADA EXITOSAMENTE EN %s <<<", SD_MOUNT_POINT);

    // Inicializar cabecera si el archivo CSV es nuevo (sin cambiar el formato existente)
    FILE *f = fopen(SD_MOUNT_POINT "/tostion.csv", "a");
    if (f != NULL) {
        long pos = ftell(f);
        if (pos == 0) {
            fprintf(f, "Tiempo_s,Fecha_Hora,Estado,Modo,Temp_C,Peso_g,Motor_Pct,Blower_Pct,PTC_Pct,Volt_V,Corr_A,Pot_W\n");
        }
        fprintf(f, "# --- SESION INICIADA ---\n");
        fclose(f);
    }

    return ESP_OK;
}

esp_err_t sdcard_logger_remount(void)
{
    if (s_sd_mutex == NULL) {
        s_sd_mutex = xSemaphoreCreateMutex();
    }

    if (s_sd_mutex != NULL && xSemaphoreTake(s_sd_mutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t ret = mount_internal();
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, ">>> TARJETA MICROSD REMONTADA EXITOSAMENTE EN %s <<<", SD_MOUNT_POINT);
    }

    if (s_sd_mutex != NULL) {
        xSemaphoreGive(s_sd_mutex);
    }
    return ret;
}

void sdcard_logger_mark_unmounted(void)
{
    s_sd_mounted = false;
    EventGroupHandle_t eg = system_events_get();
    if (eg != NULL) {
        xEventGroupClearBits(eg, EVT_SD_OK);
    }
}

bool sdcard_logger_lock(TickType_t wait_ticks)
{
    if (s_sd_mutex == NULL) return true;
    return (xSemaphoreTake(s_sd_mutex, wait_ticks) == pdTRUE);
}

void sdcard_logger_unlock(void)
{
    if (s_sd_mutex != NULL) {
        xSemaphoreGive(s_sd_mutex);
    }
}

esp_err_t sdcard_logger_record(int elapsed_sec, const char *datetime, const char *state_name,
                              const char *mode_name, float temp_c,
                              int motor_pct, int blower_pct, int ptc_pct)
{
    if (!s_sd_mounted) return ESP_ERR_INVALID_STATE;
    if (!sdcard_logger_lock(pdMS_TO_TICKS(150))) return ESP_ERR_TIMEOUT;

    if (!s_sd_mounted) {
        sdcard_logger_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    FILE *f = fopen(SD_MOUNT_POINT "/tostion.csv", "a");
    if (f == NULL) {
        sdcard_logger_mark_unmounted();
        sdcard_logger_unlock();
        return ESP_FAIL;
    }

    // Mantener las columnas históricas de peso y eléctricas como valores vacíos.
    int wr = fprintf(f, "%d,%s,%s,%s,%.2f,,%d,%d,%d,,,\n",
                     elapsed_sec,
                     datetime ? datetime : "----/--/-- --:--:--",
                     state_name ? state_name : "UNKNOWN",
                     mode_name ? mode_name : "MODE",
                     temp_c,
                     motor_pct,
                     blower_pct,
                     ptc_pct);
    int fl = fflush(f);
    int cl = fclose(f);

    if (wr < 0 || fl != 0 || cl != 0) {
        sdcard_logger_mark_unmounted();
        sdcard_logger_unlock();
        return ESP_FAIL;
    }

    s_records_count++;
    sdcard_logger_unlock();
    return ESP_OK;
}

bool sdcard_logger_is_mounted(void)
{
    return s_sd_mounted;
}

uint64_t sdcard_logger_media_id_locked(void)
{
    if (!s_sd_mounted || !s_sd_card) return 0;
    const sdmmc_cid_t *cid = &s_sd_card->cid;
    return ((uint64_t)(uint32_t)cid->serial << 32) | ((uint32_t)cid->mfg_id << 24) |
           ((uint32_t)cid->oem_id << 8) | 1U;
}

uint32_t sdcard_logger_get_count(void)
{
    return s_records_count;
}
