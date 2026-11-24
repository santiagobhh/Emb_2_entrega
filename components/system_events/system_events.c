/**
 * @file system_events.c
 * @brief Implementación del Event Group global del sistema.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 */

#include "system_events.h"
#include "esp_log.h"
#include "esp_err.h"

static const char *TAG = "SYS_EVT";
static EventGroupHandle_t s_event_group = NULL;

esp_err_t system_events_init(void)
{
    if (s_event_group != NULL) {
        return ESP_OK; // Ya inicializado
    }
    s_event_group = xEventGroupCreate();
    if (s_event_group == NULL) {
        ESP_LOGE(TAG, "ERROR: No se pudo crear el Event Group del sistema.");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Event Group global del sistema inicializado.");
    return ESP_OK;
}

EventGroupHandle_t system_events_get(void)
{
    return s_event_group;
}

