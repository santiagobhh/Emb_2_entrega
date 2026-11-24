/**
 * @file mqtt_manager.c
 * @brief Implementación del gestor MQTT de la Tostadora de Café IoT.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note Arquitectura FreeRTOS:
 *   - mqtt_task [Core 0, Pri 3, 4096 B]:
 *       Espera EVT_WIFI_CONNECTED con xEventGroupWaitBits antes de iniciar el cliente.
 *       Publica telemetría cada 2 s (QoS 0) y procesa la cola de eventos discretos.
 *       Activa/borra EVT_MQTT_CONNECTED en el Event Group global.
 *   - s_evt_queue: Cola interna (productor: FSM/sensor/botones vía mqtt_manager_post_event;
 *       consumidor: mqtt_task). Los productores usan timeout 0 y nunca bloquean.
 *
 * @note Tópicos MQTT:
 *   - tostadora/telemetria : telemetría completa, QoS 0, retain 0, 2 s
 *   - tostadora/evento     : eventos discretos, QoS 1, retain 0
 *   - tostadora/estado     : online/offline (LWT), QoS 1, retain 1
 *   - tostadora/comando    : suscripción, QoS 1 (START, STOP, PAUSE, TARE, MODE_x)
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "mqtt_manager.h"
#include "mqtt_credentials.h"
#include "roaster_fsm.h"
#include "system_events.h"
#include "wifi_manager.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "mqtt_client.h"
#include "esp_log.h"

static const char *TAG = "MQTT_MGR";

/* =========================================================================
 * Tópicos
 * ========================================================================= */
#define TOPIC_TELEMETRIA  "tostadora/telemetria"
#define TOPIC_EVENTO      "tostadora/evento"
#define TOPIC_ESTADO      "tostadora/estado"
#define TOPIC_COMANDO     "tostadora/comando"

/* =========================================================================
 * Tipos de eventos discretos internos
 * ========================================================================= */
typedef enum {
    MQTT_EVT_STATE_CHANGE = 0, ///< Cambio de estado FSM
    MQTT_EVT_EMERGENCY,        ///< Corte de emergencia térmica
    MQTT_EVT_TC_FAIL,          ///< Termocupla desconectada
} mqtt_event_type_t;

/** @brief Estructura de evento discreto enviada a la cola interna. */
typedef struct {
    mqtt_event_type_t type;
    char estado[16];           ///< Estado FSM en texto ("ROASTING", "COOLDOWN", etc.)
    char evento[32];           ///< Descripción corta del evento
    float temp;                ///< Temperatura al momento del evento
} mqtt_event_msg_t;

/* =========================================================================
 * Variables del módulo
 * ========================================================================= */
static esp_mqtt_client_handle_t s_mqtt_client = NULL;
static QueueHandle_t            s_evt_queue   = NULL;
static volatile bool            s_mqtt_ready  = false;
static volatile uint32_t        s_seq         = 0; ///< Contador de secuencia global

/* =========================================================================
 * Handler de eventos del cliente MQTT (ejecutado en contexto del cliente)
 * ========================================================================= */
static void mqtt_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t  event  = (esp_mqtt_event_handle_t)event_data;
    EventGroupHandle_t       eg     = system_events_get();

    switch ((esp_mqtt_event_id_t)event_id) {

        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, ">>> MQTT CONECTADO AL BROKER <<<");
            s_mqtt_ready = true;
            if (eg != NULL) xEventGroupSetBits(eg, EVT_MQTT_CONNECTED);

            // Publicar estado online (retain)
            esp_mqtt_client_publish(s_mqtt_client,
                TOPIC_ESTADO, "online", 6, 1, 1);

            // Suscribirse a comandos
            esp_mqtt_client_subscribe(s_mqtt_client, TOPIC_COMANDO, 1);
            ESP_LOGI(TAG, "Suscrito a: %s", TOPIC_COMANDO);
            break;

        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "MQTT desconectado del broker. Reintentando...");
            s_mqtt_ready = false;
            if (eg != NULL) xEventGroupClearBits(eg, EVT_MQTT_CONNECTED);
            break;

        case MQTT_EVENT_DATA: {
            /* ── Procesar comandos recibidos desde tostadora/comando ── */
            if (event->topic_len == 0 || event->data_len == 0) break;

            // Copiar payload a buffer nulo-terminado
            char payload[64];
            int plen = (event->data_len < (int)sizeof(payload) - 1)
                       ? event->data_len : (int)sizeof(payload) - 1;
            memcpy(payload, event->data, plen);
            payload[plen] = '\0';

            ESP_LOGI(TAG, "Comando MQTT recibido: '%s'", payload);

            roaster_cmd_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            bool valid = true;

            if (strcmp(payload, "START") == 0) {
                cmd.type = ROASTER_CMD_START_ROAST;
            } else if (strcmp(payload, "PREHEAT") == 0) {
                cmd.type = ROASTER_CMD_START_PREHEAT;
            } else if (strcmp(payload, "STOP") == 0) {
                cmd.type = ROASTER_CMD_STOP;
            } else if (strcmp(payload, "PAUSE") == 0) {
                cmd.type = ROASTER_CMD_PAUSE_RESUME;
            } else if (strcmp(payload, "TARE") == 0) {
                cmd.type = ROASTER_CMD_TARE;
            } else if (strncmp(payload, "MODE_", 5) == 0) {
                // Formato: MODE_0, MODE_1, MODE_2, MODE_3
                int m = payload[5] - '0';
                if (m >= 0 && m < ROAST_MODE_COUNT) {
                    cmd.type = ROASTER_CMD_SET_MODE;
                    cmd.mode = m;
                } else {
                    valid = false;
                }
            } else {
                valid = false;
            }

            if (valid) {
                // Enviar a la cola de la FSM — timeout corto para no bloquear el handler
                esp_err_t err = roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "Cola FSM llena — comando '%s' descartado.", payload);
                }
            } else {
                ESP_LOGW(TAG, "Payload MQTT desconocido o no permitido: '%s'", payload);
            }
            break;
        }

        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "Error MQTT: tipo=%d", event->error_handle->error_type);
            break;

        default:
            break;
    }
}

/* =========================================================================
 * Publicación de telemetría (QoS 0, sin retención)
 * ========================================================================= */
static void mqtt_publish_telemetria(void)
{
    if (!s_mqtt_ready) return; // Sin conexión: descartar (no acumular)

    roaster_telemetry_t t;
    memset(&t, 0, sizeof(t));
    roaster_fsm_get_telemetry(&t);

    float v = 0.0f, a = 0.0f, w = 0.0f;
    roaster_fsm_get_electrical(&v, &a, &w);

    uint32_t seq = ++s_seq;
    uint32_t uptime_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    char json[512];
    int n = snprintf(json, sizeof(json),
        "{"
        "\"id\":\"" DEVICE_ID "\","
        "\"seq\":%lu,"
        "\"uptime_ms\":%lu,"
        "\"temp\":%.1f,"
        "\"tc_ok\":%s,"
        "\"peso_g\":%.1f,"
        "\"estado\":\"%s\","
        "\"modo\":%d,"
        "\"pwm_ptc\":%d,"
        "\"pwm_blw\":%d,"
        "\"pwm_mtr\":%d,"
        "\"v\":%.2f,"
        "\"a\":%.3f,"
        "\"w\":%.1f,"
        "\"t_trans\":%d,"
        "\"t_cfg\":%d"
        "}",
        (unsigned long)seq,
        (unsigned long)uptime_ms,
        t.temp_actual,
        t.tc_connected ? "true" : "false",
        t.weight_g,
        t.state_str ? t.state_str : "STANDBY",
        t.mode,
        t.pwm_ptc, t.pwm_blw, t.pwm_mtr,
        v, a, w,
        t.time_elapsed_sec,
        t.time_config_sec
    );

    if (n <= 0 || n >= (int)sizeof(json)) {
        ESP_LOGW(TAG, "Buffer de telemetría insuficiente (n=%d).", n);
        return;
    }

    esp_mqtt_client_publish(s_mqtt_client, TOPIC_TELEMETRIA, json, n, 0, 0);
}

/* =========================================================================
 * Publicación de evento discreto (QoS 1)
 * ========================================================================= */
static void mqtt_publish_evento(const mqtt_event_msg_t *ev)
{
    if (!s_mqtt_ready || ev == NULL) return;

    uint32_t seq = ++s_seq;

    char json[192];
    int n = snprintf(json, sizeof(json),
        "{"
        "\"id\":\"" DEVICE_ID "\","
        "\"seq\":%lu,"
        "\"evento\":\"%s\","
        "\"estado\":\"%s\","
        "\"temp\":%.1f"
        "}",
        (unsigned long)seq,
        ev->evento,
        ev->estado,
        ev->temp
    );

    if (n <= 0 || n >= (int)sizeof(json)) {
        ESP_LOGW(TAG, "Buffer de evento insuficiente (n=%d).", n);
        return;
    }

    esp_mqtt_client_publish(s_mqtt_client, TOPIC_EVENTO, json, n, 1, 0);
    ESP_LOGI(TAG, "Evento publicado: %s / %s", ev->evento, ev->estado);
}

/* =========================================================================
 * Tarea MQTT — Core 0, prioridad 3
 * ========================================================================= */
static void mqtt_task(void *pvParameters)
{
    ESP_LOGI(TAG, "mqtt_task iniciada (Core 0, Pri 3). Esperando WiFi...");

    // Esperar conexión WiFi antes de cualquier acción de red
    EventGroupHandle_t eg = system_events_get();
    if (eg != NULL) {
        xEventGroupWaitBits(eg, EVT_WIFI_CONNECTED,
                            pdFALSE,  // No borrar el bit al salir
                            pdTRUE,   // Esperar todos los bits (solo uno aquí)
                            portMAX_DELAY);
    }
    ESP_LOGI(TAG, "WiFi disponible. Iniciando cliente MQTT...");

    // Configuración del cliente con Last Will
    const char *lwt_msg  = "offline";
    /*
     * Credenciales opcionales: se asignan post-init si el macro no está vacío,
     * para evitar que strlen() en un #if genere error de compilación.
     */
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri       = MQTT_BROKER_URL,
        .credentials.client_id    = DEVICE_ID,
        .credentials.username     = (sizeof(MQTT_USERNAME) > 1) ? MQTT_USERNAME : NULL,
        .credentials.authentication.password = (sizeof(MQTT_PASSWORD) > 1) ? MQTT_PASSWORD : NULL,
        .session.last_will.topic  = TOPIC_ESTADO,
        .session.last_will.msg    = lwt_msg,
        .session.last_will.msg_len = (int)strlen(lwt_msg),
        .session.last_will.qos    = 1,
        .session.last_will.retain = 1,
        .session.keepalive        = 30,
        .network.reconnect_timeout_ms = 5000,
    };

    s_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    if (s_mqtt_client == NULL) {
        ESP_LOGE(TAG, "ERROR: No se pudo crear el cliente MQTT.");
        vTaskDelete(NULL);
        return;
    }

    esp_mqtt_client_register_event(s_mqtt_client, ESP_EVENT_ANY_ID,
                                   mqtt_event_handler, NULL);
    esp_mqtt_client_start(s_mqtt_client);

    // Rastrear el último estado FSM para detectar cambios
    sys_state_t last_state = roaster_fsm_get_state();
    bool        last_tc_ok = roaster_fsm_is_tc_connected();

    TickType_t  xLastTelem = xTaskGetTickCount();
    const TickType_t xTelemPeriod = pdMS_TO_TICKS(2000);

    while (1) {
        // ── 1. Telemetría periódica cada 2 s ──
        TickType_t now = xTaskGetTickCount();
        if ((now - xLastTelem) >= xTelemPeriod) {
            xLastTelem = now;
            mqtt_publish_telemetria();
        }

        // ── 2. Detectar cambios de estado FSM y publicar eventos ──
        sys_state_t cur_state = roaster_fsm_get_state();
        bool        cur_tc_ok = roaster_fsm_is_tc_connected();

        if (cur_state != last_state) {
            mqtt_event_msg_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.temp = roaster_fsm_get_real_temp();

            switch (cur_state) {
                case SYS_STATE_ROASTING:   strncpy(ev.evento, "inicio_tostion",  sizeof(ev.evento) - 1); break;
                case SYS_STATE_PAUSED:     strncpy(ev.evento, "pausa",           sizeof(ev.evento) - 1); break;
                case SYS_STATE_COOLDOWN:   strncpy(ev.evento, "enfriamiento",    sizeof(ev.evento) - 1); break;
                case SYS_STATE_EMERGENCY:  strncpy(ev.evento, "emergencia",      sizeof(ev.evento) - 1); break;
                case SYS_STATE_STANDBY:    strncpy(ev.evento, "standby",         sizeof(ev.evento) - 1); break;
                case SYS_STATE_PREHEATING: strncpy(ev.evento, "precalentamiento",sizeof(ev.evento) - 1); break;
                case SYS_STATE_CHARGING:   strncpy(ev.evento, "carga_grano",     sizeof(ev.evento) - 1); break;
                default:                   strncpy(ev.evento, "cambio_estado",   sizeof(ev.evento) - 1); break;
            }

            // Mapear estado a cadena
            const char *st_str = "STANDBY";
            if      (cur_state == SYS_STATE_ROASTING)   st_str = "ROASTING";
            else if (cur_state == SYS_STATE_PAUSED)     st_str = "PAUSED";
            else if (cur_state == SYS_STATE_COOLDOWN)   st_str = "COOLDOWN";
            else if (cur_state == SYS_STATE_EMERGENCY)  st_str = "EMERGENCY";
            else if (cur_state == SYS_STATE_PREHEATING) st_str = "PREHEATING";
            else if (cur_state == SYS_STATE_CHARGING)   st_str = "CHARGING";

            strncpy(ev.estado, st_str, sizeof(ev.estado) - 1);
            mqtt_publish_evento(&ev);
            last_state = cur_state;
        }

        // ── 3. Detectar falla de termocupla ──
        if (!cur_tc_ok && last_tc_ok) {
            mqtt_event_msg_t ev;
            memset(&ev, 0, sizeof(ev));
            strncpy(ev.evento, "falla_termocupla", sizeof(ev.evento) - 1);
            strncpy(ev.estado, "TC_ERROR",         sizeof(ev.estado) - 1);
            ev.temp = roaster_fsm_get_real_temp();
            mqtt_publish_evento(&ev);
        }
        last_tc_ok = cur_tc_ok;

        // ── 4. Procesar cola de eventos discretos externos ──
        mqtt_event_msg_t ext_ev;
        while (xQueueReceive(s_evt_queue, &ext_ev, 0) == pdPASS) {
            mqtt_publish_evento(&ext_ev);
        }

        vTaskDelay(pdMS_TO_TICKS(100)); // Cadencia de 10 Hz en el bucle
    }
}

/* =========================================================================
 * Inicialización pública
 * ========================================================================= */
esp_err_t mqtt_manager_init(void)
{
    if (s_evt_queue == NULL) {
        s_evt_queue = xQueueCreate(8, sizeof(mqtt_event_msg_t));
        if (s_evt_queue == NULL) {
            ESP_LOGE(TAG, "ERROR: No se pudo crear la cola de eventos MQTT.");
            return ESP_ERR_NO_MEM;
        }
    }

    BaseType_t ret = xTaskCreatePinnedToCore(
        mqtt_task,
        "mqtt_task",
        4096,
        NULL,
        3,
        NULL,
        0  // Core 0 (pila de red)
    );

    if (ret != pdPASS) {
        ESP_LOGE(TAG, "ERROR: No se pudo crear mqtt_task.");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "mqtt_manager inicializado. mqtt_task lanzada en Core 0, Pri 3.");
    return ESP_OK;
}

