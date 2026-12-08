#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "telemetry_v2.h"
#include "config_pins.h"
#include "data_store.h"
#include "esp_log.h"
#include "mqtt_credentials.h"
#include "mqtt_manager.h"
#include "oled_display.h"
#include "serial_telemetry.h"
#include "system_events.h"
#include "time_service.h"
#include "wifi_manager.h"

static const char *TAG = "TELEMETRY_V2";
_Static_assert(ROAST_MODE_COUNT == 4, "El contrato v2 requiere cuatro perfiles");

static const char *json_bool(bool value)
{
    return value ? "true" : "false";
}

// Los campos numéricos válidos llevan pocos dígitos y precisión fija por unidad.
static void json_measurement(char out[24], bool valid, float value, int decimals)
{
    if (valid && isfinite(value)) {
        int n = snprintf(out, 24, "%.*f", decimals, value);
        if (n > 0 && n < 24) return;
    }
    memcpy(out, "null", sizeof("null"));
}

telemetry_clock_t telemetry_v2_capture_time(void)
{
    int64_t ts = time_service_now_utc();
    const char *source = ts > 0 ? time_service_source_str() : "none";
    return (telemetry_clock_t){ .epoch = strcmp(source, "none") == 0 ? 0 : ts, .source = source };
}

static bool temperature_valid(float temp_c, bool tc_fresh)
{
    return tc_fresh && temp_c > 0.0f && temp_c <= 1023.75f;
}

bool telemetry_v2_temperature_valid(const roaster_telemetry_t *sample)
{
    // Una trama con todos los bits bajos es ambigua en el MAX6675. La
    // validación es exclusiva de telemetría y no interviene en el control.
    return sample->snapshot_valid && temperature_valid(sample->temp_actual, sample->tc_sample_fresh);
}

static int append_json(char *json, int used, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static int append_json(char *json, int used, const char *fmt, ...)
{
    if (used < 0 || used >= DATA_STORE_MAX_LINE_LEN) return -1;
    size_t remaining = DATA_STORE_MAX_LINE_LEN - (size_t)used;
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(json + used, remaining, fmt, args);
    va_end(args);
    return n >= 0 && (size_t)n < remaining ? used + n : -1;
}

static int append_storage(char *json, int used)
{
    data_store_stats_t stats;
    if (!data_store_try_stats(&stats)) return append_json(json, used, ",\"sd\":null");

    char free_pct[5] = "null";
    if (stats.free_pct_valid && stats.free_pct <= 100) {
        snprintf(free_pct, sizeof(free_pct), "%u", (unsigned)stats.free_pct);
    }
    return append_json(json, used,
        ",\"sd\":{\"disponible\":%s,\"llena\":%s,\"libre_pct\":%s,\"escrituras\":%lu,"
        "\"prom_us\":%lu,\"max_us\":%lu,\"ack_seq\":%lu,\"ram\":%lu,\"descartes\":%lu,\"remontajes\":%lu}",
        json_bool(stats.sd_available), json_bool(stats.sd_full), free_pct,
        (unsigned long)stats.write_count, (unsigned long)stats.write_us_avg,
        (unsigned long)stats.write_us_max, (unsigned long)stats.ack_seq,
        (unsigned long)stats.ram_ring_used, (unsigned long)stats.dropped_count,
        (unsigned long)stats.remount_count);
}

static int append_puback(char *json, int used)
{
    mqtt_puback_stats_t stats;
    if (!mqtt_manager_try_puback_stats(&stats)) return append_json(json, used, ",\"puback\":null");

    char sample_ms[11] = "null";
    if (stats.sample_valid) snprintf(sample_ms, sizeof(sample_ms), "%lu", (unsigned long)stats.sample_ms);
    return append_json(json, used, ",\"puback\":{\"tx_ms\":%lu,\"muestra_ms\":%s,\"prom_ms\":%lu,\"max_ms\":%lu}",
        (unsigned long)stats.tx_ms, sample_ms, (unsigned long)stats.avg_ms, (unsigned long)stats.max_ms);
}

static int append_profiles(char *json, int used, const roaster_telemetry_t *t)
{
    used = append_json(json, used, ",\"perfiles\":[");
    for (int i = 0; i < ROAST_MODE_COUNT; i++) {
        used = append_json(json, used, "%s[%.1f,%d,%d,%d,%d]", i ? "," : "",
            t->m_temp[i], t->m_time[i], t->m_ptc[i], t->m_blw[i], t->m_mtr[i]);
    }
    return append_json(json, used, "]");
}

static int append_stacks(char *json, int used, const unsigned *stack_bytes)
{
    if (!stack_bytes) return append_json(json, used, ",\"pila_b\":null");

    used = append_json(json, used, ",\"pila_b\":[");
    for (size_t i = 0; i < TELEMETRY_STACK_TASK_COUNT; i++) {
        used = append_json(json, used, "%s%u", i ? "," : "", stack_bytes[i]);
    }
    return append_json(json, used, "]");
}

void telemetry_v2_enqueue_sample(const roaster_telemetry_t *t, EventBits_t bits,
                                 const telemetry_rtc_t *rtc, const bme280_sample_t *ambient,
                                 const unsigned *stack_bytes, telemetry_clock_t clock)
{
    bool tc_ok = telemetry_v2_temperature_valid(t);
    bool ptc_active = t->duty_ptc > 0;
    bool emergency = (bits & EVT_EMERGENCY) != 0 || strcmp(t->state_str, "EMERGENCY") == 0;
    char ip[16];
    bool wifi_ok = wifi_manager_get_sta_snapshot(ip, sizeof(ip));
    char cooldown[5] = "null";
    if (strcmp(t->state_str, "COOLDOWN") == 0 && t->cooldown_remaining_sec >= 0 &&
        t->cooldown_remaining_sec <= COOLDOWN_DURATION_SEC) {
        snprintf(cooldown, sizeof(cooldown), "%d", t->cooldown_remaining_sec);
    }

    char temp[24], rtc_temp[24];
    json_measurement(temp, tc_ok, t->temp_actual, 2);
    json_measurement(rtc_temp, rtc->valid && rtc->temp_c >= -40.0f && rtc->temp_c <= 85.0f,
                     rtc->temp_c, 2);

    unsigned alarms = ERR_FLAG_NONE;
    if (!tc_ok) alarms |= ERR_FLAG_TC_DISCONNECTED;
    if (tc_ok && t->temp_actual >= EMERGENCY_TEMP_CUTOFF_C) alarms |= ERR_FLAG_OVERTEMPERATURE;
    if (ptc_active && !t->duty_blw) alarms |= ERR_FLAG_INTERLOCK_BLOWER;
    if (!t->sd_ok) alarms |= ERR_FLAG_SD_NOT_MOUNTED;

    uint32_t seq = data_store_next_seq();
    if (!seq) return;
    char json[DATA_STORE_MAX_LINE_LEN];
    // Mantener la compatibilidad v2 con los campos de sensores retirados.
    int n = append_json(json, 0,
        "{\"ver\":2,\"device_id\":\"" DEVICE_ID "\",\"seq\":%lu,\"ts\":%lld,\"ts_fuente\":\"%s\","
        "\"temp_c\":%s,\"tc_ok\":%s,\"peso_g\":null,\"estado\":\"%s\",\"modo\":%d,"
        "\"pwm_ptc\":%d,\"pwm_blw\":%d,\"pwm_mtr\":%d,\"volt_v\":null,\"corr_a\":null,\"pot_w\":null,"
        "\"t_trans_s\":%d,\"t_cfg_s\":%d,\"paso\":%d,\"temp_obj_c\":%.1f,\"temp_precal_c\":%.1f,"
        "\"t_rest_s\":%d,\"t_enfr_s\":%s,\"pot_est_w\":%.2f,\"energia_est_wh\":%.7g,\"ptc_activo\":%s,"
        "\"emergencia\":%s,\"alarmas\":%u,\"pwm_raw\":[%u,%u,%u],\"hx_ok\":false,\"ina_ok\":false,"
        "\"rtc_ok\":%s,\"rtc_osf\":%s,\"temp_rtc_c\":%s,\"oled_ok\":%s,\"wifi_ok\":%s,"
        "\"mqtt_ok\":%s,\"sd_ok\":%s",
        (unsigned long)seq, (long long)clock.epoch, clock.source, temp, json_bool(tc_ok),
        t->state_str, t->mode, t->pwm_ptc, t->pwm_blw, t->pwm_mtr,
        t->time_elapsed_sec, t->time_config_sec, t->step_index, t->temp_target, t->preheat_target,
        t->time_remaining_sec, cooldown, t->power_w, t->energy_kwh * 1000.0,
        json_bool(ptc_active), json_bool(emergency), alarms,
        (unsigned)t->duty_ptc, (unsigned)t->duty_blw, (unsigned)t->duty_mtr,
        json_bool(rtc->valid),
        rtc->valid ? json_bool(rtc->osf) : "null", rtc_temp, json_bool(oled_display_is_available()),
        json_bool(wifi_ok), json_bool((bits & EVT_MQTT_CONNECTED) != 0), json_bool(t->sd_ok));
    if (ambient) {
        n = append_json(json, n, ",\"temp_amb_c\":%.2f,\"presion_hpa\":%.2f,\"humedad_pct\":%.2f",
                        ambient->temp_c, ambient->pressure_hpa, ambient->humidity_pct);
    } else {
        n = append_json(json, n, ",\"temp_amb_c\":null,\"presion_hpa\":null,\"humedad_pct\":null");
    }
    n = wifi_ok ? append_json(json, n, ",\"wifi_ip\":\"%s\"", ip)
                : append_json(json, n, ",\"wifi_ip\":null");
    n = append_profiles(json, n, t);
    n = append_storage(json, n);
    n = append_puback(json, n);
    n = append_stacks(json, n, stack_bytes);
    n = append_json(json, n, "}");
    if (n < 0) {
        ESP_LOGE(TAG, "La telemetría v2 excede %d bytes", DATA_STORE_MAX_LINE_LEN - 1);
        data_store_note_serialization_drop();
        return;
    }
    data_store_enqueue(json, seq);
}

void telemetry_v2_enqueue_event_at(const char *event, const char *state, float temp_c,
                                   bool tc_fresh, telemetry_clock_t clock)
{
    char temp[24];
    bool tc_ok = temperature_valid(temp_c, tc_fresh);
    json_measurement(temp, tc_ok, temp_c, 2);
    uint32_t seq = data_store_next_seq();
    if (!seq) return;
    char json[DATA_STORE_MAX_LINE_LEN];
    int n = append_json(json, 0,
        "{\"ver\":2,\"device_id\":\"" DEVICE_ID "\",\"seq\":%lu,\"ts\":%lld,\"ts_fuente\":\"%s\","
        "\"evento\":\"%s\",\"estado\":\"%s\",\"temp_c\":%s,\"tc_ok\":%s}",
        (unsigned long)seq, (long long)clock.epoch, clock.source, event, state, temp, json_bool(tc_ok));
    if (n < 0) {
        ESP_LOGE(TAG, "El evento v2 excede %d bytes", DATA_STORE_MAX_LINE_LEN - 1);
        data_store_note_serialization_drop();
        return;
    }
    data_store_enqueue(json, seq);
}

void telemetry_v2_enqueue_event(const char *event, const char *state,
                                const roaster_telemetry_t *sample)
{
    telemetry_v2_enqueue_event_at(event, state, sample->temp_actual,
                                 sample->snapshot_valid && sample->tc_sample_fresh,
                                 telemetry_v2_capture_time());
}
