/**
 * @file system_events.h
 * @brief Event Group global del sistema para sincronización entre subsistemas FreeRTOS.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note Permite que WiFi, MQTT, SD y FSM se notifiquen mutuamente mediante bits
 *       atómicos sin necesidad de acoplamiento directo entre componentes.
 */

#ifndef SYSTEM_EVENTS_H
#define SYSTEM_EVENTS_H

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @defgroup EventBits Bits del Event Group global del sistema
 * @{ */
#define EVT_WIFI_CONNECTED  (1 << 0)  ///< ESP32 obtuvo IP en modo STA
#define EVT_MQTT_CONNECTED  (1 << 1)  ///< Broker MQTT conectado y listo
#define EVT_SD_OK           (1 << 2)  ///< MicroSD montada y disponible
#define EVT_EMERGENCY       (1 << 3)  ///< Corte de emergencia térmica activo
#define EVT_ROASTING        (1 << 4)  ///< Tostión activa en marcha
#define EVT_TIME_VALID      (1 << 5)  ///< Hora UTC válida (desde RTC confiable o SNTP)
/** @} */

/**
 * @brief Inicializa el Event Group global. Llamar antes de cualquier otro init.
 * @return ESP_OK si el Event Group se creó correctamente.
 */
esp_err_t system_events_init(void);

/**
 * @brief Obtiene el handle del Event Group global.
 * @return Handle del Event Group, o NULL si no fue inicializado.
 */
EventGroupHandle_t system_events_get(void);

#ifdef __cplusplus
}
#endif

#endif // SYSTEM_EVENTS_H

