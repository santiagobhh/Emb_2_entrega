/**
 * @file mqtt_manager.h
 * @brief Gestor de comunicación MQTT store-and-forward para la Tostadora de Café IoT.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note Arquitectura:
 *   - Topics jerárquicos con DEVICE_ID:
 *       tostadora/<id>/telemetria (QoS 1, retain 0, cada 2 s)
 *       tostadora/<id>/evento     (QoS 1, retain 0, por evento)
 *       tostadora/<id>/estado     (QoS 1, retain 1, "online" / LWT "offline")
 *       tostadora/<id>/comando    (QoS 1, suscripción)
 *   - Reenvío confirmado store-and-forward vía data_store (ventana 8 en vuelo, PUBACK,
 *     timeout 10 s, máximo 10 mensajes/s y backoff exponencial con jitter ±20 %).
 */

#ifndef MQTT_MANAGER_H
#define MQTT_MANAGER_H

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Inicializa el gestor MQTT y arranca mqtt_task en Core 0 (Pri 3, pila 6144 B).
 *        Debe llamarse después de wifi_manager_init() y data_store_init() en app_main.
 * @return ESP_OK si la inicialización fue correcta.
 */
esp_err_t mqtt_manager_init(void);

/**
 * @brief Retorna el handle de mqtt_task para monitoreo de marca de agua de pila.
 */
TaskHandle_t mqtt_manager_get_task_handle(void);

typedef struct {
    uint32_t tx_ms;
    uint32_t sample_ms;
    uint32_t avg_ms;
    uint32_t max_ms;
    bool sample_valid;
} mqtt_puback_stats_t;

/** @brief Devuelve las últimas métricas PUBACK sin esperar por el mutex. */
bool mqtt_manager_try_puback_stats(mqtt_puback_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif // MQTT_MANAGER_H
