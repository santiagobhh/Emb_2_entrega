/**
 * @file mqtt_manager.c
 * @brief Gestor MQTT store-and-forward, PUBACK confirmado y backoff exponencial.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 *
 * @note QoS 1 obligatorio en telemetría, eventos y estado:
 *       La tarea retira el prefijo de publicaciones confirmadas con PUBACK.
 *       El progreso persistente de SD se guarda por posición. La Raspberry Pi
 *       deduplica posibles retransmisiones por (device_id, seq).
 *
 * @note Nunca depende del outbox interno de esp-mqtt para durabilidad:
 *       las tramas pendientes durables permanecen en la SD hasta confirmación.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdatomic.h>

#include "mqtt_manager.h"
#include "mqtt_credentials.h"
#include "roaster_fsm.h"
#include "system_events.h"
#include "wifi_manager.h"
#include "data_store.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "mqtt_client.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_log.h"

static const char *TAG = "MQTT_MGR";

/* =========================================================================
 * Topics jerárquicos construidos en compilación con DEVICE_ID
 * ========================================================================= */
#define TOPIC_TELEMETRIA  "tostadora/" DEVICE_ID "/telemetria"
#define TOPIC_EVENTO      "tostadora/" DEVICE_ID "/evento"
#define TOPIC_ESTADO      "tostadora/" DEVICE_ID "/estado"
#define TOPIC_COMANDO     "tostadora/" DEVICE_ID "/comando"

/* =========================================================================
 * Parámetros store-and-forward y backoff exponencial
 * ========================================================================= */
#define MQTT_INFLIGHT_WINDOW    8
#define MQTT_PUBACK_TIMEOUT_US  (10LL * 1000000LL)  ///< Reenvío si no llega PUBACK en 10 s
#define MQTT_MIN_PUB_GAP_US     (100LL * 1000LL)    ///< Máximo 10 mensajes/s en ráfagas
#define MQTT_LOOP_PERIOD_MS     50

static const uint32_t s_backoff_table_ms[] = {
    1000, 2000, 4000, 8000, 16000, 32000, 60000
};
#define BACKOFF_LEVELS (sizeof(s_backoff_table_ms) / sizeof(s_backoff_table_ms[0]))

typedef struct {
    int      msg_id;
    data_store_delivery_t record;
    int64_t  sent_us;
    int64_t  sample_us;
    bool     backlog;
    bool     acked;
} inflight_slot_t;

typedef struct {
    int msg_id;
    int64_t received_us;
} puback_notice_t;

/* =========================================================================
 * Estado del módulo
 * ========================================================================= */
static esp_mqtt_client_handle_t s_mqtt_client    = NULL;
static TaskHandle_t             s_mqtt_task_hdl  = NULL;
static SemaphoreHandle_t        s_stats_mutex = NULL;
static QueueHandle_t            s_puback_queue = NULL;

static _Atomic bool     s_mqtt_ready        = false;
static _Atomic bool     s_need_reconnect    = false;
static _Atomic bool     s_just_connected    = false;
static _Atomic bool     s_just_disconnected = false;
static _Atomic uint32_t s_disconnect_tick   = 0;
static _Atomic uint32_t s_backlog_through_seq = 0;

// La ventana pertenece exclusivamente a mqtt_task, en orden de envío.
static inflight_slot_t s_inflight[MQTT_INFLIGHT_WINDOW];
static size_t          s_inflight_count = 0;
static int             s_online_id = 0;
static int64_t         s_online_sent_us = 0;

/* Estadísticas de latencia PUBACK */
static uint32_t s_puback_cnt        = 0;
static uint32_t s_publish_count;
static uint32_t s_backlog_publish_count;
static uint32_t s_backlog_puback_count;
static uint64_t s_puback_ms_sum     = 0;
static uint32_t s_puback_ms_max     = 0;
static uint32_t s_last_tx_ack_ms    = 0;
static uint32_t s_last_sample_ack_ms = 0;
static bool s_last_sample_ack_valid = false;

/* =========================================================================
 * Procesamiento de comandos entrantes desde tostadora/<id>/comando
 * ========================================================================= */
static void handle_incoming_command(const char *data, int data_len)
{
    if (data == NULL || data_len <= 0) return;

    char payload[64];
    int plen = (data_len < (int)sizeof(payload) - 1)
               ? data_len : (int)sizeof(payload) - 1;
    memcpy(payload, data, plen);
    payload[plen] = '\0';

    ESP_LOGI(TAG, "Comando MQTT recibido en %s: '%s'", TOPIC_COMANDO, payload);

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
        ESP_LOGI(TAG, "TARE no disponible: la celda de carga fue retirada.");
        return;
    } else if (strcmp(payload, "MODE") == 0) {
        cmd.type = ROASTER_CMD_CYCLE_MODE;
    } else if (strncmp(payload, "MODE_", 5) == 0 && payload[6] == '\0') {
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
        esp_err_t err = roaster_fsm_post_command(&cmd, pdMS_TO_TICKS(10));
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Cola FSM llena — comando '%s' descartado.", payload);
        }
    } else {
        ESP_LOGW(TAG, "Payload MQTT desconocido o no permitido: '%s'", payload);
    }
}

/* =========================================================================
 * Gestión de ventana en vuelo (msg_id -> seq)
 * ========================================================================= */
static void consume_pubacks(void)
{
    puback_notice_t notice;
    while (xQueueReceive(s_puback_queue, &notice, 0) == pdTRUE) {
        if (notice.msg_id == s_online_id) {
            s_online_id = 0;
            continue;
        }
        for (size_t i = 0; i < s_inflight_count; i++) {
            inflight_slot_t *slot = &s_inflight[i];
            if (slot->msg_id != notice.msg_id || slot->acked) continue;
            slot->acked = true;
            int64_t now_us = notice.received_us;
            uint32_t tx_ms = (uint32_t)((now_us - slot->sent_us) / 1000LL);
            xSemaphoreTake(s_stats_mutex, portMAX_DELAY);
            s_last_tx_ack_ms = tx_ms;
            s_puback_cnt++;
            if (slot->backlog) s_backlog_puback_count++;
            s_puback_ms_sum += tx_ms;
            if (tx_ms > s_puback_ms_max) s_puback_ms_max = tx_ms;

            s_last_sample_ack_valid = slot->sample_us > 0;
            if (s_last_sample_ack_valid) {
                s_last_sample_ack_ms = (uint32_t)((now_us - slot->sample_us) / 1000LL);
            } else {
                s_last_sample_ack_ms = 0;
            }
            xSemaphoreGive(s_stats_mutex);
            ESP_LOGI(TAG, "PUBACK id=%d seq=%lu latencia=%lu ms ventana=%u/%u pendiente_previo=%d",
                     notice.msg_id, (unsigned long)slot->record.seq, (unsigned long)tx_ms,
                     (unsigned)s_inflight_count, MQTT_INFLIGHT_WINDOW, slot->backlog);
            break;
        }
    }

}

static void retire_confirmed(void)
{
    // Se retira el prefijo confirmado de envíos reales, aunque sus seq tengan huecos.
    while (s_inflight_count && s_inflight[0].acked) {
        data_store_delivery_t record = s_inflight[0].record;
        esp_err_t err = data_store_mark_acked(&record);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            return; // Conservar el PUBACK y volver a aplicar cuando se libere el almacén.
        }
        s_inflight_count--;
        memmove(s_inflight, s_inflight + 1, s_inflight_count * sizeof(s_inflight[0]));
        ESP_LOGI(TAG, "Retirado seq=%lu origen=%s pos=%lu:%lu ack_seq=%lu ventana=%u/%u%s",
                 (unsigned long)record.seq, record.file_idx ? "SD" : "RAM",
                 (unsigned long)record.file_idx, (unsigned long)record.end_offset,
                 (unsigned long)data_store_get_ack_seq(), (unsigned)s_inflight_count, MQTT_INFLIGHT_WINDOW,
                 err == ESP_ERR_INVALID_STATE ? " (montaje anterior; sin mover posición SD)" : "");
    }
}

/* =========================================================================
 * Handler de eventos del cliente MQTT (no ejecuta reconexión ni bloqueos)
 * ========================================================================= */
static void mqtt_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;
    EventGroupHandle_t      eg    = system_events_get();

    switch ((esp_mqtt_event_id_t)event_id) {

        case MQTT_EVENT_CONNECTED:
            s_backlog_through_seq = data_store_latest_seq();
            s_mqtt_ready     = true;
            s_need_reconnect = false;
            s_just_connected = true;
            if (eg != NULL) xEventGroupSetBits(eg, EVT_MQTT_CONNECTED);

            ESP_LOGI(TAG, ">>> MQTT CONECTADO AL BROKER (session_present=%d) <<<",
                     event->session_present);

            // Suscribir comandos, la tarea de aplicación encola el estado retenido.
            if (s_mqtt_ready && eg != NULL && (xEventGroupGetBits(eg) & EVT_MQTT_CONNECTED)) {
                esp_mqtt_client_subscribe(event->client, TOPIC_COMANDO, 1);
            }
            break;

        case MQTT_EVENT_DISCONNECTED:
            s_mqtt_ready        = false;
            s_need_reconnect    = true;
            s_just_disconnected = true;
            s_disconnect_tick   = xTaskGetTickCount();
            if (eg != NULL) xEventGroupClearBits(eg, EVT_MQTT_CONNECTED);
            ESP_LOGW(TAG, "MQTT_EVENT_DISCONNECTED recibido (backoff manejado por mqtt_task).");
            break;

        case MQTT_EVENT_PUBLISHED: {
            // El callback puede adelantarse al retorno de enqueue. Solo la tarea
            // MQTT asocia el ID a su registro y consume los eventos encolados.
            puback_notice_t notice = { .msg_id = event->msg_id, .received_us = esp_timer_get_time() };
            if (xQueueSend(s_puback_queue, &notice, 0) != pdTRUE) {
                ESP_LOGW(TAG, "Cola PUBACK llena para id=%d; se reintentará si vence la ventana.", event->msg_id);
            }
            break;
        }

        case MQTT_EVENT_DATA:
            if (event->topic_len > 0 && event->data_len > 0) {
                if (event->topic_len == (int)strlen(TOPIC_COMANDO) &&
                    strncmp(event->topic, TOPIC_COMANDO, event->topic_len) == 0) {
                    handle_incoming_command(event->data, event->data_len);
                }
            }
            break;

        case MQTT_EVENT_ERROR:
            if (event->error_handle) {
                ESP_LOGE(TAG, "MQTT_EVENT_ERROR: tipo=%d, connect_rc=%d, sock_errno=%d",
                         event->error_handle->error_type,
                         event->error_handle->connect_return_code,
                         event->error_handle->esp_transport_sock_errno);
            }
            break;

        default:
            break;
    }
}

static uint32_t compute_backoff_with_jitter_ms(uint8_t idx)
{
    if (idx >= BACKOFF_LEVELS) idx = BACKOFF_LEVELS - 1;
    uint32_t base = s_backoff_table_ms[idx];
    // Jitter ±20 %: rango [80..120] %
    int32_t jitter_pct = (int32_t)(esp_random() % 41U) - 20;
    return (uint32_t)(((int64_t)base * (100 + jitter_pct)) / 100);
}

/* =========================================================================
 * Tarea MQTT — Core 0, prioridad 3, pila 6144 B
 * ========================================================================= */
static esp_err_t start_mqtt_client(void)
{
    const char *lwt_msg = "offline";
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri                  = MQTT_BROKER_URL,
        .credentials.client_id               = DEVICE_ID,
        .credentials.username                = (sizeof(MQTT_USERNAME) > 1) ? MQTT_USERNAME : NULL,
        .credentials.authentication.password = (sizeof(MQTT_PASSWORD) > 1) ? MQTT_PASSWORD : NULL,
        .session.last_will.topic             = TOPIC_ESTADO,
        .session.last_will.msg               = lwt_msg,
        .session.last_will.msg_len           = (int)strlen(lwt_msg),
        .session.last_will.qos               = 1,
        .session.last_will.retain            = 1,
        .session.keepalive                   = 30,
        .network.disable_auto_reconnect      = true,
        .buffer.out_size                     = DATA_STORE_MAX_LINE_LEN + 64,
        .outbox.limit                        = (MQTT_INFLIGHT_WINDOW + 2) * (DATA_STORE_MAX_LINE_LEN + 64),
    };

    s_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    if (!s_mqtt_client) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_mqtt_client_register_event(s_mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    if (err == ESP_OK) err = esp_mqtt_client_start(s_mqtt_client);
    if (err != ESP_OK) {
        esp_mqtt_client_destroy(s_mqtt_client);
        s_mqtt_client = NULL;
    }
    return err;
}

static bool recreate_client(EventGroupHandle_t eg)
{
    // Con esta versión de ESP-MQTT, destroy detiene y espera su tarea interna.
    esp_err_t err = esp_mqtt_client_destroy(s_mqtt_client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "No se pudo detener el cliente MQTT: %s", esp_err_to_name(err));
        return false;
    }
    // Solo tras detener al productor de PUBACK se descarta su cola, de modo
    // que un ID del cliente antiguo no pueda confirmar un envío del nuevo.
    s_mqtt_client = NULL;
    s_mqtt_ready = false;
    s_need_reconnect = false;
    s_just_connected = false;
    s_just_disconnected = false;
    if (eg) xEventGroupClearBits(eg, EVT_MQTT_CONNECTED);
    s_inflight_count = 0;
    s_online_id = 0;
    xQueueReset(s_puback_queue);
    return true;
}

static bool id_in_window(int msg_id)
{
    for (size_t i = 0; i < s_inflight_count; i++) {
        if (s_inflight[i].msg_id == msg_id) return true;
    }
    return false;
}

static esp_err_t select_and_publish(EventGroupHandle_t eg, char *payload, size_t cap)
{
    const data_store_delivery_t *after_sd = NULL;
    uint32_t after_ram_seq = 0;
    for (size_t i = 0; i < s_inflight_count; i++) {
        const data_store_delivery_t *record = &s_inflight[i].record;
        if (record->file_idx) after_sd = record;
        else after_ram_seq = record->seq;
    }
    data_store_delivery_t record;
    esp_err_t err = data_store_peek_pending(after_sd, after_ram_seq, payload, cap, &record);
    if (err != ESP_OK) return err;

    ESP_LOGI(TAG, "Seleccionado seq=%lu origen=%s pos=%lu:%lu ventana=%u/%u",
             (unsigned long)record.seq, record.file_idx ? "SD" : "RAM",
             (unsigned long)record.file_idx, (unsigned long)record.end_offset,
             (unsigned)s_inflight_count, MQTT_INFLIGHT_WINDOW);
    EventBits_t bits = eg ? xEventGroupGetBits(eg) : 0;
    if (!s_mqtt_ready || !(bits & EVT_MQTT_CONNECTED)) return ESP_ERR_INVALID_STATE;

    const char *topic = strstr(payload, "\"evento\":") ? TOPIC_EVENTO : TOPIC_TELEMETRIA;
    int64_t queued_us = esp_timer_get_time();
    int msg_id = esp_mqtt_client_enqueue(s_mqtt_client, topic, payload, (int)strlen(payload), 1, 0, true);
    if (msg_id <= 0) {
        ESP_LOGW(TAG, "PUBLISH no encolado para seq=%lu (id=%d)", (unsigned long)record.seq, msg_id);
        return ESP_FAIL;
    }
    if (msg_id == s_online_id || id_in_window(msg_id)) {
        ESP_LOGE(TAG, "ID MQTT %d duplicado al encolar seq=%lu; se volverá a leer la ventana.",
                 msg_id, (unsigned long)record.seq);
        return ESP_ERR_INVALID_RESPONSE;
    }
    bool backlog = record.seq <= s_backlog_through_seq;
    s_inflight[s_inflight_count++] = (inflight_slot_t){
        .msg_id = msg_id, .record = record, .sent_us = queued_us,
        .sample_us = data_store_get_sample_time_us(record.seq),
        .backlog = backlog,
    };
    s_publish_count++;
    if (backlog) s_backlog_publish_count++;
    ESP_LOGI(TAG, "PUBLISH QoS1 encolado id=%d seq=%lu tópico=%s ventana=%u/%u pendiente_previo=%d",
             msg_id, (unsigned long)record.seq, topic, (unsigned)s_inflight_count, MQTT_INFLIGHT_WINDOW, backlog);
    return ESP_OK;
}

static void mqtt_task(void *pvParameters)
{
    ESP_LOGI(TAG, "mqtt_task iniciada (Core 0, Pri 3, 6144 B). Esperando EVT_WIFI_CONNECTED...");
    EventGroupHandle_t eg = system_events_get();
    if (eg) xEventGroupWaitBits(eg, EVT_WIFI_CONNECTED, pdFALSE, pdTRUE, portMAX_DELAY);
    ESP_LOGI(TAG, "WiFi disponible. Iniciando cliente MQTT (ack_seq diagnóstico=%lu)",
             (unsigned long)data_store_get_ack_seq());

    uint8_t  backoff_idx       = 0;
    uint32_t target_backoff_ms = compute_backoff_with_jitter_ms(0);
    int64_t  last_pub_us       = 0;
    int64_t  last_latency_log_us = esp_timer_get_time();
    int64_t  link_up_us = 0;
    int64_t  start_after_us = 0;
    bool     reset_pending = false;
    esp_err_t last_selection = ESP_ERR_NOT_FOUND;
    bool     prev_wifi_up      = true;

    char payload_buf[DATA_STORE_MAX_LINE_LEN];

    while (1) {
        EventBits_t bits = (eg != NULL) ? xEventGroupGetBits(eg) : 0;
        bool wifi_up = (bits & EVT_WIFI_CONNECTED) != 0;
        bool mqtt_up = s_mqtt_ready && ((bits & EVT_MQTT_CONNECTED) != 0);
        if (!s_mqtt_client) {
            if (wifi_up && esp_timer_get_time() >= start_after_us) {
                esp_err_t err = start_mqtt_client();
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "No se pudo iniciar MQTT: %s", esp_err_to_name(err));
                    start_after_us = esp_timer_get_time() + 1000000LL;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(MQTT_LOOP_PERIOD_MS));
            continue;
        }

        if (reset_pending) {
            if (esp_timer_get_time() >= start_after_us) {
                reset_pending = !recreate_client(eg);
                start_after_us = esp_timer_get_time() + 1000000LL;
            }
            vTaskDelay(pdMS_TO_TICKS(MQTT_LOOP_PERIOD_MS));
            continue;
        }

        // Incluso si cayó la conexión, los PUBACK recibidos siguen siendo válidos.
        consume_pubacks();
        retire_confirmed();

        // ── 1. Detectar transiciones WiFi ──
        if (!wifi_up && prev_wifi_up) {
            ESP_LOGW(TAG, "Transición red: WiFi STA desconectado -> pausando intentos MQTT.");
            s_mqtt_ready = false;
            if (eg != NULL) xEventGroupClearBits(eg, EVT_MQTT_CONNECTED);
            if (esp_mqtt_client_get_state(s_mqtt_client) == MQTT_CLIENT_STATE_CONNECTED) {
                esp_mqtt_client_disconnect(s_mqtt_client);
            }
        } else if (wifi_up && !prev_wifi_up) {
            ESP_LOGI(TAG, "Transición red: WiFi STA reconectado -> habilitando reconexión MQTT.");
            backoff_idx       = 0;
            target_backoff_ms = compute_backoff_with_jitter_ms(0);
            s_need_reconnect  = true;
            s_disconnect_tick = xTaskGetTickCount() - pdMS_TO_TICKS(target_backoff_ms);
        }
        prev_wifi_up = wifi_up;

        // ESP-MQTT conserva los IDs de su outbox durante una reconexión normal.
        if (atomic_exchange(&s_just_connected, false)) {
            backoff_idx = 0;
            target_backoff_ms = compute_backoff_with_jitter_ms(0);
            link_up_us = esp_timer_get_time();
            if (s_mqtt_ready && !s_online_id) {
                s_online_sent_us = esp_timer_get_time();
                int id = esp_mqtt_client_enqueue(s_mqtt_client, TOPIC_ESTADO, "online", 6, 1, 1, true);
                if (id > 0 && id_in_window(id)) {
                    ESP_LOGE(TAG, "ID MQTT %d duplicado al publicar estado; se preservan los pendientes.", id);
                    reset_pending = true;
                    continue;
                }
                if (id > 0) s_online_id = id;
                else ESP_LOGW(TAG, "No se encoló el estado online (id=%d).", id);
            }
            ESP_LOGI(TAG, "Store-and-forward activo: ack_seq=%lu ventana=%u/%u pendientes_hasta_seq=%lu",
                     (unsigned long)data_store_get_ack_seq(), (unsigned)s_inflight_count,
                     MQTT_INFLIGHT_WINDOW, (unsigned long)s_backlog_through_seq);
        }

        if (atomic_exchange(&s_just_disconnected, false)) {
            target_backoff_ms = compute_backoff_with_jitter_ms(backoff_idx);
            ESP_LOGW(TAG, "Desconexión MQTT detectada. Próximo reintento en %lu ms (nivel %u).",
                     (unsigned long)target_backoff_ms, (unsigned)backoff_idx);
        }

        // ── 3. Reconexión con backoff exponencial en mqtt_task (solo si hay WiFi) ──
        if (wifi_up && !mqtt_up && s_need_reconnect) {
            TickType_t now_tick = xTaskGetTickCount();
            if (now_tick - s_disconnect_tick >= pdMS_TO_TICKS(target_backoff_ms)) {
                esp_mqtt_client_connection_state_t st = esp_mqtt_client_get_state(s_mqtt_client);
                if (st == MQTT_CLIENT_STATE_WAITING_RECONNECT ||
                    st == MQTT_CLIENT_STATE_DISCONNECTED) {
                    ESP_LOGI(TAG, "Reconectando MQTT (nivel backoff %u, espera previa %lu ms)...",
                             (unsigned)backoff_idx, (unsigned long)target_backoff_ms);
                    esp_err_t rc = esp_mqtt_client_reconnect(s_mqtt_client);
                    s_disconnect_tick = now_tick;
                    if (backoff_idx + 1 < BACKOFF_LEVELS) {
                        backoff_idx++;
                    }
                    target_backoff_ms = compute_backoff_with_jitter_ms(backoff_idx);
                    if (rc != ESP_OK) {
                        ESP_LOGD(TAG, "esp_mqtt_client_reconnect retornó %s", esp_err_to_name(rc));
                    }
                }
            }
        }

        // ── 4. Store-and-forward cuando EVT_MQTT_CONNECTED está activo ──
        if (wifi_up && mqtt_up) {
            int64_t now_us = esp_timer_get_time();
            if (s_inflight_count && !s_inflight[0].acked &&
                now_us - s_inflight[0].sent_us >= MQTT_PUBACK_TIMEOUT_US &&
                now_us - link_up_us >= MQTT_PUBACK_TIMEOUT_US) {
                ESP_LOGW(TAG, "Timeout PUBACK: seq=%lu id=%d ventana=%u/%u; se releerán los pendientes.",
                         (unsigned long)s_inflight[0].record.seq, s_inflight[0].msg_id,
                         (unsigned)s_inflight_count, MQTT_INFLIGHT_WINDOW);
                reset_pending = true;
            } else if (s_online_id && now_us - s_online_sent_us >= MQTT_PUBACK_TIMEOUT_US &&
                       now_us - link_up_us >= MQTT_PUBACK_TIMEOUT_US) {
                ESP_LOGW(TAG, "Timeout PUBACK de estado (id=%d); se recreará el cliente.", s_online_id);
                reset_pending = true;
            } else if (s_inflight_count < MQTT_INFLIGHT_WINDOW && now_us - last_pub_us >= MQTT_MIN_PUB_GAP_US) {
                last_pub_us = now_us;
                last_selection = select_and_publish(eg, payload_buf, sizeof(payload_buf));
                if (last_selection == ESP_ERR_INVALID_RESPONSE) reset_pending = true;
            }

            // Registrar resumen de latencias PUBACK cada 30 s
            if ((now_us - last_latency_log_us) >= (30LL * 1000000LL)) {
                last_latency_log_us = now_us;
                uint32_t avg_ms = (s_puback_cnt > 0) ? (uint32_t)(s_puback_ms_sum / s_puback_cnt) : 0;
                ESP_LOGI(TAG, "Latencia PUBACK: tx_ultima=%lu ms, muestra->PUBACK=%lu ms, prom=%lu ms, max=%lu ms (ack_seq=%lu, ventana=%u/%u, selección=%s)",
                         (unsigned long)s_last_tx_ack_ms,
                         (unsigned long)s_last_sample_ack_ms,
                         (unsigned long)avg_ms,
                         (unsigned long)s_puback_ms_max,
                         (unsigned long)data_store_get_ack_seq(), (unsigned)s_inflight_count,
                         MQTT_INFLIGHT_WINDOW, esp_err_to_name(last_selection));
                ESP_LOGI("MET_MQTT", "encolados=%lu puback=%lu reenvios_encolados=%lu reenvios_puback=%lu muestra_ms_valida=%d",
                         (unsigned long)s_publish_count, (unsigned long)s_puback_cnt,
                         (unsigned long)s_backlog_publish_count, (unsigned long)s_backlog_puback_count,
                         s_last_sample_ack_valid);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(MQTT_LOOP_PERIOD_MS));
    }
}

/* =========================================================================
 * Inicialización pública
 * ========================================================================= */
esp_err_t mqtt_manager_init(void)
{
    if (!s_stats_mutex) s_stats_mutex = xSemaphoreCreateMutex();
    if (!s_puback_queue) s_puback_queue = xQueueCreate(MQTT_INFLIGHT_WINDOW * 2, sizeof(puback_notice_t));
    if (!s_stats_mutex || !s_puback_queue) return ESP_ERR_NO_MEM;

    BaseType_t ret = xTaskCreatePinnedToCore(
        mqtt_task,
        "mqtt_task",
        6144,
        NULL,
        3,
        &s_mqtt_task_hdl,
        0  // Core 0 (pila de red)
    );

    if (ret != pdPASS) {
        ESP_LOGE(TAG, "ERROR: No se pudo crear mqtt_task.");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "mqtt_manager inicializado. mqtt_task lanzada en Core 0, Pri 3 (pila 6144 B).");
    return ESP_OK;
}

TaskHandle_t mqtt_manager_get_task_handle(void)
{
    return s_mqtt_task_hdl;
}

bool mqtt_manager_try_puback_stats(mqtt_puback_stats_t *out)
{
    if (!out || !s_stats_mutex || xSemaphoreTake(s_stats_mutex, 0) != pdTRUE) return false;
    bool valid = s_puback_cnt != 0;
    if (valid) {
        *out = (mqtt_puback_stats_t){
            .tx_ms = s_last_tx_ack_ms,
            .sample_ms = s_last_sample_ack_ms,
            .avg_ms = (uint32_t)(s_puback_ms_sum / s_puback_cnt),
            .max_ms = s_puback_ms_max,
            .sample_valid = s_last_sample_ack_valid,
        };
    }
    xSemaphoreGive(s_stats_mutex);
    return valid;
}
