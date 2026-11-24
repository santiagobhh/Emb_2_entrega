/**
 * @file mqtt_manager.h
 * @brief Gestor de comunicación MQTT para la Tostadora de Café IoT.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note Publica telemetría periódica (QoS 0, 2 s), eventos discretos (QoS 1)
 *       y mantiene el estado online/offline (Last Will, retain).
 *       Se suscribe a tostadora/comando para recibir comandos remotos.
 */

#ifndef MQTT_MANAGER_H
#define MQTT_MANAGER_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Inicializa el gestor MQTT: crea la cola de eventos, arranca mqtt_task en Core 0.
 *        Debe llamarse después de wifi_manager_init() en app_main.
 * @return ESP_OK si la inicialización fue correcta.
 */
esp_err_t mqtt_manager_init(void);

#ifdef __cplusplus
}
#endif

#endif // MQTT_MANAGER_H

