/**
 * @file time_service.c
 * @brief Hora UTC desde el DS3231, con sincronización SNTP opcional.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 */

#include <stdio.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "time_service.h"
#include "rtc_ds3231.h"
#include "system_events.h"
#include "sdkconfig.h"
#if CONFIG_TOSTADORA_SNTP
#include "mqtt_credentials.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#endif

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "TIME_SVC";

/** @brief Mínimo epoch plausible: 2024-01-01 00:00:00 UTC. */
#define MIN_VALID_UTC_EPOCH     1704067200LL
#define RTC_REDISCIPLINE_US     (600LL * 1000000LL)
static _Atomic time_source_t s_source = TIME_SRC_NONE;
static TaskHandle_t s_time_task = NULL;
static int64_t s_last_disc_us = 0;

#if CONFIG_TOSTADORA_SNTP
/** @brief Intervalo de resincronización SNTP: 1 hora (ms). */
#define SNTP_RESYNC_MS          3600000U
static portMUX_TYPE           s_sntp_mux         = portMUX_INITIALIZER_UNLOCKED;
static int64_t                s_pending_sntp_s  = 0;
static bool                   s_sntp_started    = false;
static int64_t                s_last_sntp_us    = 0;
#endif

/**
 * @brief Convierte struct tm en UTC a epoch UNIX sin depender de la variable TZ.
 */
static int64_t utc_tm_to_epoch(const struct tm *tm_utc)
{
    if (tm_utc == NULL) return 0;
    int64_t y = (int64_t)tm_utc->tm_year + 1900;
    int m     = tm_utc->tm_mon + 1;
    int d     = tm_utc->tm_mday;

    y -= (m <= 2) ? 1 : 0;
    int64_t era  = (y >= 0 ? y : y - 399) / 400;
    uint64_t yoe = (uint64_t)(y - era * 400);
    uint64_t doy = (153ULL * (uint64_t)(m + (m > 2 ? -3 : 9)) + 2ULL) / 5ULL + (uint64_t)d - 1ULL;
    uint64_t doe = yoe * 365ULL + yoe / 4ULL - yoe / 100ULL + doy;
    int64_t days = era * 146097LL + (int64_t)doe - 719468LL;

    return days * 86400LL
         + (int64_t)tm_utc->tm_hour * 3600LL
         + (int64_t)tm_utc->tm_min  * 60LL
         + (int64_t)tm_utc->tm_sec;
}

static bool time_is_valid(void)
{
    EventGroupHandle_t eg = system_events_get();
    if (eg != NULL && (xEventGroupGetBits(eg) & EVT_TIME_VALID)) {
        return (time(NULL) >= MIN_VALID_UTC_EPOCH);
    }
    return false;
}

#if CONFIG_TOSTADORA_SNTP
/**
 * @brief Callback invocado por SNTP tras actualizar el reloj del sistema.
 *        Delega la escritura I2C al DS3231 hacia time_svc_task para no bloquear LwIP.
 */
static void sntp_sync_notification_cb(struct timeval *tv)
{
    int64_t epoch = tv ? (int64_t)tv->tv_sec : (int64_t)time(NULL);
    if (epoch < MIN_VALID_UTC_EPOCH) return;
    s_source = TIME_SRC_SNTP;

    EventGroupHandle_t eg = system_events_get();
    if (eg != NULL) {
        xEventGroupSetBits(eg, EVT_TIME_VALID);
    }

    portENTER_CRITICAL(&s_sntp_mux);
    s_pending_sntp_s = epoch;
    portEXIT_CRITICAL(&s_sntp_mux);

    if (s_time_task != NULL) {
        xTaskNotifyGive(s_time_task);
    }
}

static void start_sntp_service(void)
{
    if (s_sntp_started) {
        esp_sntp_restart();
        ESP_LOGI(TAG, "SNTP reiniciado tras reconexión WiFi.");
        return;
    }

    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    cfg.smooth_sync      = false;
    cfg.wait_for_sync    = false;
    cfg.start            = true;
    cfg.sync_cb          = sntp_sync_notification_cb;

    size_t idx = 0;
#ifdef NTP_SERVER_LOCAL
    if (strlen(NTP_SERVER_LOCAL) > 0 && idx < CONFIG_LWIP_SNTP_MAX_SERVERS) {
        cfg.servers[idx++] = NTP_SERVER_LOCAL;
    }
#endif
    if (idx < CONFIG_LWIP_SNTP_MAX_SERVERS) {
        cfg.servers[idx++] = "pool.ntp.org";
    }
    cfg.num_of_servers = idx;

    esp_sntp_set_sync_interval(SNTP_RESYNC_MS);

    esp_err_t ret = esp_netif_sntp_init(&cfg);
    if (ret == ESP_OK) {
        s_sntp_started = true;
        ESP_LOGI(TAG, "SNTP iniciado (%u servidor(es), resincronización cada 1 h; primario=%s).",
                 (unsigned)idx, cfg.servers[0]);
    } else {
        ESP_LOGE(TAG, "Error al iniciar esp_netif_sntp: %s", esp_err_to_name(ret));
    }
}

static void handle_sntp_rtc_update(int64_t new_utc)
{
    s_last_sntp_us   = esp_timer_get_time();
    s_last_disc_us   = s_last_sntp_us;

    if (new_utc < MIN_VALID_UTC_EPOCH) {
        return;
    }

    // Leer hora previa del RTC (si es confiable) para calcular el ajuste aplicado
    struct tm old_tm;
    bool old_osf = true;
    esp_err_t rd_ret = rtc_ds3231_read_utc(&old_tm, &old_osf);
    int64_t diff_s = 0;
    bool have_old = (rd_ret == ESP_OK && !old_osf);
    if (have_old) {
        int64_t old_utc = utc_tm_to_epoch(&old_tm);
        diff_s = new_utc - old_utc;
    }

    time_t t_utc = (time_t)new_utc;
    struct tm tm_utc;
    gmtime_r(&t_utc, &tm_utc);

    if (rtc_ds3231_is_available()) {
        esp_err_t wr_ret = rtc_ds3231_write_utc(&tm_utc);
        if (wr_ret == ESP_OK) {
            // Limpiar OSF únicamente después de escribir UTC exitosamente
            esp_err_t osf_ret = rtc_ds3231_clear_osf();
            if (osf_ret != ESP_OK) {
                ESP_LOGW(TAG, "SNTP escribió RTC UTC=%lld; no se pudo confirmar limpieza OSF (%s).",
                         (long long)new_utc, esp_err_to_name(osf_ret));
            } else if (have_old) {
                ESP_LOGI(TAG, "SNTP sincronizado: ajuste del RTC = %lld s (UTC=%lld)",
                         (long long)diff_s, (long long)new_utc);
            } else {
                ESP_LOGI(TAG, "SNTP sincronizado: RTC inicializado desde estado OSF/inválido (UTC=%lld)",
                         (long long)new_utc);
            }
        } else {
            ESP_LOGE(TAG, "SNTP sincronizado pero falló escritura al RTC (%s); OSF no limpiado.",
                     esp_err_to_name(wr_ret));
        }
    } else {
        ESP_LOGI(TAG, "SNTP sincronizado: DS3231 no disponible, UTC=%lld",
                 (long long)new_utc);
    }
}
#endif

static void rediscipline_from_rtc(void)
{
    if (!rtc_ds3231_is_available()) return;

    struct tm tm_rtc;
    bool osf = true;
    esp_err_t ret = rtc_ds3231_read_utc(&tm_rtc, &osf);
    if (ret != ESP_OK || osf) {
        ESP_LOGW(TAG, "Re-disciplina omitida: RTC no confiable (ret=%s, OSF=%d).",
                 esp_err_to_name(ret), osf ? 1 : 0);
        return;
    }

    int64_t rtc_epoch = utc_tm_to_epoch(&tm_rtc);
    if (rtc_epoch < MIN_VALID_UTC_EPOCH) {
        ESP_LOGW(TAG, "Re-disciplina omitida: epoch RTC inválido (%lld).", (long long)rtc_epoch);
        return;
    }

    int64_t sys_now = (int64_t)time(NULL);
    int64_t drift   = rtc_epoch - sys_now;

    struct timeval tv = {
        .tv_sec  = (time_t)rtc_epoch,
        .tv_usec = 0
    };
    settimeofday(&tv, NULL);
    s_source = TIME_SRC_RTC;

    EventGroupHandle_t eg = system_events_get();
    if (eg != NULL) {
        xEventGroupSetBits(eg, EVT_TIME_VALID);
    }

    ESP_LOGI(TAG, "Reloj del sistema ajustado desde DS3231 UTC (delta=%lld s).",
             (long long)drift);
}

#if !CONFIG_TOSTADORA_SNTP
static void try_set_rtc_from_console(void)
{
    // La consola UART de ESP-IDF lee sin bloquear. Acotar el trabajo por iteración.
    static char line[sizeof("RTC 4102444799")];
    static size_t len;
    static bool overflow;
    for (unsigned i = 0; i < 32; i++) {
        int ch = getchar();
        if (ch == EOF) {
            clearerr(stdin);
            return;
        }
        if (ch != '\r' && ch != '\n') {
            if (len < sizeof(line) - 1) line[len++] = (char)ch;
            else overflow = true;
            continue;
        }

        bool valid = !overflow && len == sizeof(line) - 1 && memcmp(line, "RTC ", 4) == 0;
        int64_t epoch = 0;
        for (size_t j = 4; valid && j < len; j++) {
            valid = line[j] >= '0' && line[j] <= '9';
            if (valid) epoch = epoch * 10 + line[j] - '0';
        }
        len = 0;
        overflow = false;
        if (!valid || epoch < MIN_VALID_UTC_EPOCH || epoch > 4102444799LL) continue;

        time_t utc = (time_t)epoch;
        struct tm tm_utc;
        gmtime_r(&utc, &tm_utc);
        esp_err_t err = rtc_ds3231_write_utc(&tm_utc);
        if (err == ESP_OK) err = rtc_ds3231_clear_osf();
        if (err == ESP_OK) {
            rediscipline_from_rtc();
        } else {
            ESP_LOGW(TAG, "No se pudo ajustar el DS3231 por consola: %s", esp_err_to_name(err));
        }
        return;
    }
}
#endif

static void time_svc_task(void *pvParameters)
{
    ESP_LOGI(TAG, "time_svc_task iniciada (Core 0, Pri 2).");
#if CONFIG_TOSTADORA_SNTP
    bool prev_wifi = false;
#endif

    while (1) {
#if CONFIG_TOSTADORA_SNTP
        EventGroupHandle_t eg = system_events_get();
        EventBits_t bits = (eg != NULL) ? xEventGroupGetBits(eg) : 0;
        bool wifi_up = (bits & EVT_WIFI_CONNECTED) != 0;

        if (wifi_up && !prev_wifi) {
            start_sntp_service();
        }
        prev_wifi = wifi_up;

        portENTER_CRITICAL(&s_sntp_mux);
        int64_t pending_epoch = s_pending_sntp_s;
        s_pending_sntp_s = 0;
        portEXIT_CRITICAL(&s_sntp_mux);
        if (pending_epoch) {
            handle_sntp_rtc_update(pending_epoch);
        }
#else
        if (!time_is_valid()) try_set_rtc_from_console();
#endif

        int64_t now_us = esp_timer_get_time();
#if CONFIG_TOSTADORA_SNTP
        if (now_us - s_last_sntp_us < RTC_REDISCIPLINE_US) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
            continue;
        }
#endif
        if (now_us - s_last_disc_us >= RTC_REDISCIPLINE_US) {
            s_last_disc_us = now_us;
            rediscipline_from_rtc();
        }

#if CONFIG_TOSTADORA_SNTP
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
#else
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(time_is_valid() ? 5000 : 100));
#endif
    }
}

esp_err_t time_service_init(void)
{
    s_last_disc_us = esp_timer_get_time();
#if CONFIG_TOSTADORA_SNTP
    s_last_sntp_us = s_last_disc_us;
#endif

    if (rtc_ds3231_is_available()) {
        struct tm tm_rtc;
        bool osf = true;
        esp_err_t ret = rtc_ds3231_read_utc(&tm_rtc, &osf);

        if (ret == ESP_OK && !osf) {
            int64_t epoch = utc_tm_to_epoch(&tm_rtc);
            if (epoch >= MIN_VALID_UTC_EPOCH) {
                struct timeval tv = {
                    .tv_sec  = (time_t)epoch,
                    .tv_usec = 0
                };
                settimeofday(&tv, NULL);
                s_source = TIME_SRC_RTC;

                EventGroupHandle_t eg = system_events_get();
                if (eg != NULL) {
                    xEventGroupSetBits(eg, EVT_TIME_VALID);
                }

                ESP_LOGI(TAG, "Reloj del sistema inicializado desde DS3231 UTC: %04d-%02d-%02d %02d:%02d:%02dZ (epoch=%lld)",
                         tm_rtc.tm_year + 1900, tm_rtc.tm_mon + 1, tm_rtc.tm_mday,
                         tm_rtc.tm_hour, tm_rtc.tm_min, tm_rtc.tm_sec, (long long)epoch);
            } else {
                ESP_LOGW(TAG, "RTC con fecha anterior a 2024 (%lld).", (long long)epoch);
                s_source = TIME_SRC_NONE;
            }
        } else {
            ESP_LOGW(TAG, "RTC DS3231 no confiable al arrancar (OSF=%d, ret=%s).",
                     osf ? 1 : 0, esp_err_to_name(ret));
            s_source = TIME_SRC_NONE;
        }
    } else {
        ESP_LOGW(TAG, "DS3231 ausente al arrancar; hora en estado NONE.");
        s_source = TIME_SRC_NONE;
    }
#if !CONFIG_TOSTADORA_SNTP
    if (!time_is_valid() && rtc_ds3231_is_available()) {
        ESP_LOGW(TAG, "Para ajustar el DS3231, envíe RTC seguido del epoch UTC por la consola.");
    }
#endif

    BaseType_t ok = xTaskCreatePinnedToCore(
        time_svc_task,
        "time_svc_task",
        3072,
        NULL,
        2,
        &s_time_task,
        0
    );
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "No se pudo crear time_svc_task.");
        return ESP_FAIL;
    }

    return ESP_OK;
}

int64_t time_service_now_utc(void)
{
    if (!time_is_valid()) {
        return 0;
    }
    return (int64_t)time(NULL);
}

time_source_t time_service_source(void)
{
    if (!time_is_valid()) {
        return TIME_SRC_NONE;
    }
    return s_source;
}

const char *time_service_source_str(void)
{
    switch (time_service_source()) {
        case TIME_SRC_SNTP: return "sntp";
        case TIME_SRC_RTC:  return "rtc";
        default:            return "none";
    }
}

void time_service_format_local(char *out_datetime, size_t dt_len,
                               char *out_time, size_t tm_len)
{
    int64_t utc = time_service_now_utc();
    if (utc <= 0) {
        if (out_datetime && dt_len > 0) snprintf(out_datetime, dt_len, "----/--/-- --:--:--");
        if (out_time     && tm_len > 0) snprintf(out_time, tm_len, "--:--:--");
        return;
    }

    time_t local_t = (time_t)(utc + TZ_OFFSET_SEC);
    struct tm tm_loc;
    gmtime_r(&local_t, &tm_loc);

    if (out_datetime && dt_len > 0) {
        unsigned yr = (unsigned)(tm_loc.tm_year + 1900) % 10000U;
        unsigned mo = (unsigned)(tm_loc.tm_mon + 1) % 100U;
        unsigned da = (unsigned)tm_loc.tm_mday % 100U;
        unsigned hr = (unsigned)tm_loc.tm_hour % 100U;
        unsigned mi = (unsigned)tm_loc.tm_min % 100U;
        unsigned sc = (unsigned)tm_loc.tm_sec % 100U;
        snprintf(out_datetime, dt_len, "%04u/%02u/%02u %02u:%02u:%02u",
                 yr, mo, da, hr, mi, sc);
    }
    if (out_time && tm_len > 0) {
        unsigned hr = (unsigned)tm_loc.tm_hour % 100U;
        unsigned mi = (unsigned)tm_loc.tm_min % 100U;
        unsigned sc = (unsigned)tm_loc.tm_sec % 100U;
        snprintf(out_time, tm_len, "%02u:%02u:%02u", hr, mi, sc);
    }
}

TaskHandle_t time_service_get_task_handle(void)
{
    return s_time_task;
}

