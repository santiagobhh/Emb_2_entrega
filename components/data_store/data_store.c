/**
 * @file data_store.c
 * @brief Cola persistente store-and-forward (SD CSV, lectura JSONL histórica, RAM y NVS).
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdatomic.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "data_store.h"
#include "sdcard_logger.h"
#include "time_service.h"
#include "config_pins.h"
#include "system_events.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_vfs_fat.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"

static const char *TAG = "DATA_STORE";

#define OUTBOX_DIR              SD_MOUNT_POINT "/outbox"
#define OUTBOX_MAX_FILE_BYTES   (256U * 1024U)
#define OUTBOX_FSYNC_LINES      10U
#define OUTBOX_FSYNC_US         (5LL * 1000000LL)
#define OUTBOX_REMOUNT_US       (10LL * 1000000LL)
#define OUTBOX_RETENTION_DAYS   7LL
#define OUTBOX_RETENTION_US     (60LL * 1000000LL)
#define NVS_ACK_PERIOD_US       (30LL * 1000000LL)
#define NVS_NAMESPACE           "tost_store"
#define NVS_KEY_SEQ_HINT        "seq_hint"
#define NVS_KEY_ACK_SEQ         "ack_seq"
#define NVS_KEY_ACK_POSITION    "ack_pos_v2"
#define OUTBOX_MAX_FILE_INDEX   999999U

#define SAMPLE_HISTORY_CAP      16
#define FILE_INDEX_BATCH        64
#define RETENTION_FILES_PER_PASS 4
// Payload máximo, CRLF y NUL. Los mensajes en memoria solo llevan NUL.
#define OUTBOX_READ_BUFFER_LEN  (DATA_STORE_MAX_LINE_LEN + 2)
#define OUTBOX_CSV_HEADER "device_id,seq,ts,ts_fuente,mqtt_ok,wifi_ok,estado,evento,modo,temp_c,temp_amb_c,presion_hpa,humedad_pct,payload_json\n"
#define OUTBOX_CSV_CELL_CAP  32U

typedef struct {
    uint32_t seq;
    uint16_t len;
    char     json[DATA_STORE_MAX_LINE_LEN];
} store_msg_t;

typedef struct {
    uint32_t idx;
    uint32_t min_seq;
    uint32_t max_seq;
    int64_t  last_ts;
    uint32_t size_bytes;
    bool     is_csv;
    bool     ends_with_newline;
    bool     has_invalid_records;
    bool     saved_position_matches;
} outbox_file_info_t;

typedef struct {
    uint64_t media_id;
    uint32_t file_idx;
    uint32_t offset;
    uint32_t seq;
    uint32_t confirmed_max_seq;
} store_ack_position_t;

/* =========================================================================
 * Estado del módulo
 * ========================================================================= */
static SemaphoreHandle_t s_store_mutex = NULL;
static SemaphoreHandle_t s_seq_mutex   = NULL;
static QueueHandle_t     s_write_queue = NULL;
static TaskHandle_t      s_writer_task = NULL;

/* Contadores NVS y secuencia */
static _Atomic uint32_t s_seq_counter = 0;
static uint32_t s_nvs_seq_saved = 0;
static _Atomic uint32_t s_ack_seq = 0;
static uint32_t s_legacy_ack_seq = 0;
static store_ack_position_t s_saved_ack;
static data_store_delivery_t s_sd_ack;
static uint64_t s_media_id;
static uint32_t s_media_epoch;
static unsigned s_pending_sd_acks;
static int64_t  s_last_ack_nvs_us = 0;

/* Archivo activo en SD */
static FILE    *s_active_fp      = NULL;
static uint32_t s_active_idx     = 0;
static uint32_t s_active_size    = 0;
static uint32_t s_active_day     = 0;
static uint32_t s_unfsynced_cnt  = 0;
static int64_t  s_last_fsync_us  = 0;

static uint32_t s_retention_after_idx = 0;

/* Registro ligero de instante de muestreo (us) para medir latencia muestra->PUBACK */
typedef struct {
    uint32_t seq;
    int64_t  sample_us;
} sample_ts_entry_t;
static sample_ts_entry_t s_sample_ts[SAMPLE_HISTORY_CAP];
static size_t            s_sample_ts_idx = 0;
static portMUX_TYPE       s_sample_ts_mux = portMUX_INITIALIZER_UNLOCKED;

/* Anillo en RAM de 64 mensajes ante SD ausente o llena */
static store_msg_t s_ram_ring[DATA_STORE_RAM_RING_CAP];
static size_t      s_ring_head = 0;
static size_t      s_ring_tail = 0;
static size_t      s_ring_cnt  = 0;

/* Métricas y flags de error */
static uint32_t s_write_count    = 0;
static uint64_t s_write_us_sum   = 0;
static uint32_t s_write_us_max   = 0;
static _Atomic uint32_t s_write_epoch;
static _Atomic uint32_t s_generated_count;
static _Atomic uint32_t s_enqueued_count;
static _Atomic uint32_t s_generation_drops;
static uint32_t s_sd_appends;
static uint32_t s_fsync_errors;
static _Atomic uint32_t s_dropped_count  = 0;
static _Atomic uint32_t s_remount_count  = 0;
static uint32_t s_last_free_pct  = 100;
static _Atomic bool s_free_pct_valid = false;
static _Atomic bool s_sd_full        = false;
static _Atomic bool s_sd_err_evt = false;
static bool     s_prev_sd_ok     = false;

static const char *const s_csv_columns[] = {
    "\"device_id\":", "\"seq\":", "\"ts\":", "\"ts_fuente\":", "\"mqtt_ok\":", "\"wifi_ok\":",
    "\"estado\":", "\"evento\":", "\"modo\":", "\"temp_c\":", "\"temp_amb_c\":",
    "\"presion_hpa\":", "\"humedad_pct\":",
};
#define OUTBOX_CSV_COLUMNS (sizeof(s_csv_columns) / sizeof(s_csv_columns[0]))
#define OUTBOX_CSV_ROW_CAP (OUTBOX_CSV_COLUMNS * (OUTBOX_CSV_CELL_CAP + 1U) + 2U * DATA_STORE_MAX_LINE_LEN + 4U)
// Acceso bajo el mutex del almacén, o en el escaneo inicial previo a crear tareas.
static char s_csv_row[OUTBOX_CSV_ROW_CAP];

/* =========================================================================
 * Utilidades de parseo y NVS
 * ========================================================================= */
static bool parse_json_u32(const char *line, const char *pattern, uint32_t *out)
{
    if (!line || !pattern || !out) return false;
    const char *p = strstr(line, pattern);
    if (!p) return false;
    p += strlen(pattern);
    while (*p == ' ' || *p == '\t') p++;
    if (*p < '0' || *p > '9') return false;
    char *end;
    errno = 0;
    unsigned long parsed = strtoul(p, &end, 10);
    if (errno == ERANGE || parsed == 0 || parsed > UINT32_MAX) return false;
    while (*end == ' ' || *end == '\t') end++;
    if (*end != ',' && *end != '}') return false;
    *out = (uint32_t)parsed;
    return true;
}

static bool parse_json_i64(const char *line, const char *pattern, int64_t *out)
{
    if (!line || !pattern || !out) return false;
    const char *p = strstr(line, pattern);
    if (!p) return false;
    p += strlen(pattern);
    while (*p == ' ' || *p == '\t') p++;
    if ((*p < '0' || *p > '9') && *p != '-') return false;
    *out = (int64_t)strtoll(p, NULL, 10);
    return true;
}

static esp_err_t nvs_load_u32(const char *key, uint32_t *out_val)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    err = nvs_get_u32(h, key, out_val);
    nvs_close(h);
    return err;
}

static esp_err_t nvs_save_u32(const char *key, uint32_t val)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u32(h, key, val);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

static void maybe_persist_seq_hint(uint32_t seq, bool force)
{
    if (seq > s_nvs_seq_saved && (force || seq - s_nvs_seq_saved >= 10U) &&
        nvs_save_u32(NVS_KEY_SEQ_HINT, seq) == ESP_OK) {
        s_nvs_seq_saved = seq;
    }
}

static esp_err_t load_ack_position(store_ack_position_t *position)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    size_t size = sizeof(*position);
    err = nvs_get_blob(h, NVS_KEY_ACK_POSITION, position, &size);
    nvs_close(h);
    if (err == ESP_OK && (size != sizeof(*position) || !position->media_id ||
                         !position->file_idx || position->file_idx > OUTBOX_MAX_FILE_INDEX ||
                         !position->offset || position->offset > OUTBOX_MAX_FILE_BYTES || !position->seq ||
                         position->confirmed_max_seq < position->seq)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return err;
}

static void maybe_persist_sd_ack(bool force)
{
    int64_t now_us = esp_timer_get_time();
    if (!s_pending_sd_acks || !s_media_id) return;
    if (!force && s_pending_sd_acks < 10U && now_us - s_last_ack_nvs_us < NVS_ACK_PERIOD_US) return;

    const store_ack_position_t position = {
        .media_id = s_media_id, .file_idx = s_sd_ack.file_idx,
        .offset = s_sd_ack.end_offset, .seq = s_sd_ack.seq,
        .confirmed_max_seq = s_ack_seq,
    };
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, NVS_KEY_ACK_POSITION, &position, sizeof(position));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err == ESP_OK) {
        s_saved_ack = position;
        s_pending_sd_acks = 0;
        s_last_ack_nvs_us = now_us;
        ESP_LOGI(TAG, "ACK SD persistido: archivo=%lu offset=%lu seq=%lu",
                 (unsigned long)position.file_idx, (unsigned long)position.offset, (unsigned long)position.seq);
    } else {
        ESP_LOGW(TAG, "No se guardó la posición ACK en NVS: %s", esp_err_to_name(err));
    }
}

/* =========================================================================
 * Gestión de archivos outbox_NNNNNN.csv y outbox_NNNNNN.jsonl históricos
 * ========================================================================= */
static void make_outbox_path(uint32_t idx, bool csv, char *buf, size_t cap)
{
    snprintf(buf, cap, OUTBOX_DIR "/outbox_%06lu.%s", (unsigned long)idx, csv ? "csv" : "jsonl");
}

static bool resolve_outbox_path(uint32_t idx, char *path, size_t cap, bool *csv)
{
    struct stat st;
    make_outbox_path(idx, true, path, cap);
    *csv = stat(path, &st) == 0;
    if (*csv) return true;
    if (errno != ENOENT) return false;
    make_outbox_path(idx, false, path, cap);
    return true;
}

static bool parse_outbox_filename(const char *name, uint32_t *out_idx, bool *out_csv)
{
    if (strncmp(name, "outbox_", 7) != 0) return false;
    size_t len = strlen(name);
    bool csv = len == 17 && strcmp(name + 13, ".csv") == 0;
    if (!csv && (len != 19 || strcmp(name + 13, ".jsonl") != 0)) return false;
    if (out_csv) *out_csv = csv;
    char num[7];
    memcpy(num, name + 7, 6);
    num[6] = '\0';
    for (int i = 0; i < 6; i++) {
        if (num[i] < '0' || num[i] > '9') return false;
    }
    *out_idx = (uint32_t)strtoul(num, NULL, 10);
    return (*out_idx > 0);
}

static int cmp_u32_asc(const void *a, const void *b)
{
    uint32_t va = *(const uint32_t *)a;
    uint32_t vb = *(const uint32_t *)b;
    return (va < vb) ? -1 : (va > vb ? 1 : 0);
}

/**
 * @brief Obtiene el siguiente lote de índices ordenados, sin limitar el total en disco.
 */
static int list_outbox_indices(uint32_t after, uint32_t out_indices[FILE_INDEX_BATCH])
{
    DIR *dir = opendir(OUTBOX_DIR);
    if (!dir) return -1;

    size_t count = 0;
    size_t largest = 0;
    struct dirent *ent;
    errno = 0;
    while ((ent = readdir(dir)) != NULL) {
        uint32_t idx = 0;
        if (!parse_outbox_filename(ent->d_name, &idx, NULL) || idx <= after) continue;
        if (count < FILE_INDEX_BATCH) {
            out_indices[count] = idx;
            if (idx > out_indices[largest]) largest = count;
            count++;
        } else if (idx < out_indices[largest]) {
            out_indices[largest] = idx;
            for (size_t i = 0; i < count; i++) {
                if (out_indices[i] > out_indices[largest]) largest = i;
            }
        }
    }
    bool failed = errno != 0;
    closedir(dir);
    if (failed) return -1;

    if (count > 1) {
        qsort(out_indices, count, sizeof(uint32_t), cmp_u32_asc);
    }
    return count;
}

/**
 * @brief Inspecciona un archivo outbox para extraer primer/último seq y último ts.
 */
static size_t encode_csv_row(const char *json, size_t len)
{
    char *dst = s_csv_row;
    for (size_t i = 0; i < OUTBOX_CSV_COLUMNS; i++) {
        const char *field = s_csv_columns[i];
        const char *value = strstr(json, field);
        if (value) {
            value += strlen(field);
            while (*value == ' ') value++;
            bool quoted = *value == '"';
            if (quoted) value++;
            size_t count = strcspn(value, quoted ? "\"\r\n" : ",}\r\n");
            if (count <= OUTBOX_CSV_CELL_CAP && strcspn(value, ",\"\r\n") >= count &&
                (quoted || count != 4 || memcmp(value, "null", 4) != 0)) {
                memcpy(dst, value, count);
                dst += count;
            }
        }
        *dst++ = ',';
    }
    *dst++ = '"';
    for (size_t i = 0; i < len; i++) {
        if (json[i] == '"') *dst++ = '"';
        *dst++ = json[i];
    }
    *dst++ = '"';
    *dst++ = '\n';
    *dst = '\0';
    return (size_t)(dst - s_csv_row);
}

static bool decode_csv_payload(const char *row, char line[OUTBOX_READ_BUFFER_LEN])
{
    for (size_t i = 0; i < OUTBOX_CSV_COLUMNS; i++) {
        row = strchr(row, ',');
        if (!row) return false;
        row++;
    }
    if (*row++ != '"') return false;
    size_t n = 0;
    while (*row) {
        char value = *row++;
        if (value == '"') {
            if (!*row) {
                line[n] = '\0';
                return n >= 2 && line[0] == '{' && line[n - 1] == '}';
            }
            if (*row++ != '"') return false;
        }
        if (n >= DATA_STORE_MAX_LINE_LEN - 1U) return false;
        line[n++] = value;
    }
    return false;
}

static bool read_outbox_line(FILE *file, bool csv, char line[OUTBOX_READ_BUFFER_LEN], bool *had_invalid)
{
    char *raw = csv ? s_csv_row : line;
    size_t capacity = csv ? sizeof(s_csv_row) : OUTBOX_READ_BUFFER_LEN;
    while (fgets(raw, (int)capacity, file) != NULL) {
        size_t len = strlen(raw);
        if (len && raw[len - 1] != '\n' && !feof(file)) {
            int c;
            do { c = fgetc(file); } while (c != '\n' && c != EOF);
            if (had_invalid) *had_invalid = true;
            continue;
        }
        if (csv && strcmp(raw, OUTBOX_CSV_HEADER) == 0 &&
            ftell(file) == (long)(sizeof(OUTBOX_CSV_HEADER) - 1U)) continue;
        while (len && (raw[len - 1] == '\n' || raw[len - 1] == '\r')) raw[--len] = '\0';
        if (csv ? decode_csv_payload(raw, line) :
            (len >= 2 && len < DATA_STORE_MAX_LINE_LEN && line[0] == '{' && line[len - 1] == '}')) {
            return true;
        }
        if (had_invalid) *had_invalid = true;
    }
    return false;
}

static bool inspect_outbox_file(uint32_t idx, bool csv, outbox_file_info_t *info)
{
    memset(info, 0, sizeof(*info));
    info->idx = idx;
    info->is_csv = csv;

    char path[64];
    make_outbox_path(idx, csv, path, sizeof(path));

    struct stat st;
    if (stat(path, &st) != 0) return false;
    info->size_bytes = (uint32_t)st.st_size;

    FILE *f = fopen(path, "r");
    if (!f) return false;

    char line[OUTBOX_READ_BUFFER_LEN];
    while (read_outbox_line(f, csv, line, &info->has_invalid_records)) {
        uint32_t sq = 0;
        if (parse_json_u32(line, "\"seq\":", &sq)) {
            if (info->min_seq == 0 || sq < info->min_seq) info->min_seq = sq;
            if (sq > info->max_seq) info->max_seq = sq;
            if (idx == s_saved_ack.file_idx && sq == s_saved_ack.seq &&
                ftell(f) == (long)s_saved_ack.offset) info->saved_position_matches = true;
        } else {
            info->has_invalid_records = true;
        }
        int64_t ts = 0;
        if (parse_json_i64(line, "\"ts\":", &ts) && ts > 0) {
            info->last_ts = ts;
        }
    }
    bool ok = !ferror(f);
    if (ok && info->size_bytes) {
        ok = fseek(f, -1, SEEK_END) == 0;
        if (ok) {
            int last = fgetc(f);
            info->ends_with_newline = last == '\n';
            ok = last != EOF;
        }
    }
    fclose(f);
    return ok;
}

static esp_err_t ensure_outbox_dir(void)
{
    struct stat st;
    if (stat(OUTBOX_DIR, &st) == 0) {
        return ESP_OK;
    }
    if (mkdir(OUTBOX_DIR, 0775) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "No se pudo crear %s (errno=%d).", OUTBOX_DIR, errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static int64_t start_write_timing(void)
{
    s_write_epoch++;
    return esp_timer_get_time();
}

static int sync_active_file(void)
{
    int result = fsync(fileno(s_active_fp));
    if (result != 0) {
        s_fsync_errors++;
        ESP_LOGW(TAG, "fsync outbox falló: archivo=%lu errno=%d",
                 (unsigned long)s_active_idx, errno);
    }
    return result;
}

static void record_write_timing(int64_t start_us)
{
    int64_t dt = esp_timer_get_time() - start_us;
    s_write_epoch++;
    if (dt < 0) dt = 0;
    uint32_t dtu = (uint32_t)dt;
    s_write_count++;
    s_write_us_sum += dtu;
    if (dtu > s_write_us_max) {
        s_write_us_max = dtu;
    }
}

static void close_active_file(void)
{
    if (s_active_fp != NULL) {
        int64_t t0 = start_write_timing();
        fflush(s_active_fp);
        sync_active_file();
        fclose(s_active_fp);
        record_write_timing(t0);

        s_active_fp     = NULL;
        s_unfsynced_cnt = 0;
        s_last_fsync_us = esp_timer_get_time();
    }
}

static esp_err_t open_outbox_file(uint32_t idx, uint32_t day_utc)
{
    if (!idx || idx > OUTBOX_MAX_FILE_INDEX) return ESP_ERR_INVALID_SIZE;
    if (!sdcard_logger_lock(pdMS_TO_TICKS(200))) {
        return ESP_ERR_TIMEOUT;
    }

    if (ensure_outbox_dir() != ESP_OK) {
        sdcard_logger_unlock();
        return ESP_FAIL;
    }

    close_active_file();

    char path[64];
    make_outbox_path(idx, true, path, sizeof(path));
    FILE *f = fopen(path, "a");
    if (!f) {
        sdcard_logger_unlock();
        return ESP_FAIL;
    }

    long sz = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (sz < 0 || (sz == 0 && (fputs(OUTBOX_CSV_HEADER, f) == EOF || fflush(f) != 0))) {
        fclose(f);
        sdcard_logger_unlock();
        return ESP_FAIL;
    }
    if (sz == 0) sz = (long)(sizeof(OUTBOX_CSV_HEADER) - 1U);
    s_active_fp     = f;
    s_active_idx    = idx;
    s_active_size   = (sz > 0) ? (uint32_t)sz : 0;
    s_active_day    = day_utc;
    s_unfsynced_cnt = 0;
    s_last_fsync_us = esp_timer_get_time();

    sdcard_logger_unlock();
    ESP_LOGI(TAG, "Archivo outbox activo: %s (%lu bytes)", path, (unsigned long)s_active_size);
    return ESP_OK;
}

static uint32_t current_utc_day(void)
{
    int64_t utc = time_service_now_utc();
    return (utc > 0) ? (uint32_t)(utc / 86400LL) : 0U;
}

/* =========================================================================
 * Anillo en RAM (64 mensajes) y Caché caliente (16 líneas)
 * ========================================================================= */
static esp_err_t ram_ring_push(const char *json, uint16_t len, uint32_t seq)
{
    if (s_ring_cnt == DATA_STORE_RAM_RING_CAP) {
        s_dropped_count++;
        ESP_LOGW(TAG, "RAM llena: seq nuevo=%lu rechazado; se conservan los pendientes.", (unsigned long)seq);
        return ESP_ERR_NO_MEM;
    }
    store_msg_t *slot = &s_ram_ring[s_ring_head];
    slot->seq = seq;
    slot->len = (len < DATA_STORE_MAX_LINE_LEN) ? len : (DATA_STORE_MAX_LINE_LEN - 1);
    memcpy(slot->json, json, slot->len);
    slot->json[slot->len] = '\0';

    s_ring_head = (s_ring_head + 1U) % DATA_STORE_RAM_RING_CAP;
    s_ring_cnt++;
    return ESP_OK;
}

/* =========================================================================
 * Retención y verificación de espacio en SD
 * ========================================================================= */
static void run_retention_check(void)
{
    if (!sdcard_logger_is_mounted()) return;
    if (!sdcard_logger_lock(pdMS_TO_TICKS(200))) return;

    uint64_t total_b = 0, free_b = 0;
    if (esp_vfs_fat_info(SD_MOUNT_POINT, &total_b, &free_b) == ESP_OK && total_b > 0) {
        s_last_free_pct = (uint32_t)((free_b * 100ULL) / total_b);
    }

    int64_t now_utc = time_service_now_utc();
    uint32_t indices[FILE_INDEX_BATCH];
    bool checkpoint_valid = s_media_id && s_sd_ack.file_idx && s_saved_ack.media_id == s_media_id;
    int listed = (checkpoint_valid || s_legacy_ack_seq) ? list_outbox_indices(s_retention_after_idx, indices) : 0;
    size_t count = listed > 0 ? (size_t)listed : 0;
    size_t limit = count < RETENTION_FILES_PER_PASS ? count : RETENTION_FILES_PER_PASS;
    for (size_t i = 0; i < limit; i++) {
        uint32_t idx = indices[i];
        if (idx == s_active_idx) continue;

        outbox_file_info_t info;
        char path[64];
        bool csv;
        if (!resolve_outbox_path(idx, path, sizeof(path), &csv) ||
            !inspect_outbox_file(idx, csv, &info) || info.has_invalid_records || !info.max_seq) continue;
        bool covered = checkpoint_valid &&
                       (idx < s_saved_ack.file_idx ||
                        (idx == s_saved_ack.file_idx && info.size_bytes <= s_saved_ack.offset));
        if (!covered && info.max_seq > s_legacy_ack_seq) continue;

        bool expired_7d = (now_utc > 0 && info.last_ts > 0 &&
                           (now_utc - info.last_ts) > (OUTBOX_RETENTION_DAYS * 86400LL));
        bool low_space = s_last_free_pct < 10U;
        if (expired_7d || low_space) {
            if (unlink(path) == 0) {
                ESP_LOGI(TAG, "Retención: eliminado %s (seq máximo=%lu, confirmación=%s, %s).",
                         path, (unsigned long)info.max_seq, covered ? "posición SD" : "NVS legado",
                         low_space ? "espacio < 10%" : "> 7 días");
                if (esp_vfs_fat_info(SD_MOUNT_POINT, &total_b, &free_b) == ESP_OK && total_b > 0) {
                    s_last_free_pct = (uint32_t)((free_b * 100ULL) / total_b);
                }
            }
        }
    }
    s_retention_after_idx = limit < count ? indices[limit - 1] : 0;

    // Verificar si queda espacio para seguir escribiendo
    s_free_pct_valid = esp_vfs_fat_info(SD_MOUNT_POINT, &total_b, &free_b) == ESP_OK && total_b > 0;
    if (s_free_pct_valid) {
        s_last_free_pct = (uint32_t)((free_b * 100ULL) / total_b);
        if (free_b < 8192ULL) {
            if (!s_sd_full) {
                s_sd_full = true;
                s_sd_err_evt = true;
                ESP_LOGE(TAG, "SD llena con datos sin confirmar (%llu B libres). Pasando a buffer RAM.",
                         (unsigned long long)free_b);
            }
        } else {
            s_sd_full = false;
        }
    }

    sdcard_logger_unlock();
}

/**
 * @brief Escribe una línea directamente en el archivo SD activo (llamador posee s_store_mutex).
 */
static esp_err_t write_line_to_sd_locked(const char *line, uint16_t len, uint32_t seq)
{
    uint32_t day_now = current_utc_day();

    if (s_active_fp == NULL) {
        uint32_t next_idx = (s_active_idx > 0) ? s_active_idx : 1U;
        if (open_outbox_file(next_idx, day_now) != ESP_OK) {
            return ESP_FAIL;
        }
    }

    size_t row_len = encode_csv_row(line, len);
    bool has_rows = s_active_size > sizeof(OUTBOX_CSV_HEADER) - 1U;
    // Rotar por bytes del CSV ya codificado o al cambiar el día UTC.
    bool need_size_rot = s_active_size + row_len > OUTBOX_MAX_FILE_BYTES && has_rows;
    bool need_day_rot  = day_now != 0 && s_active_day != 0 && day_now != s_active_day && has_rows;
    if (s_active_day == 0 && day_now != 0) {
        s_active_day = day_now;
    }

    if (need_size_rot || need_day_rot) {
        ESP_LOGI(TAG, "Rotando outbox (%s).", need_day_rot ? "cambio día UTC" : "límite 256 KB");
        if (open_outbox_file(s_active_idx + 1U, day_now) != ESP_OK) {
            return ESP_FAIL;
        }
        run_retention_check();
        if (s_sd_full) return ESP_ERR_NO_MEM;
        row_len = encode_csv_row(line, len);  // La retención usa el mismo búfer temporal.
    }

    if (!sdcard_logger_lock(pdMS_TO_TICKS(200))) {
        return ESP_ERR_TIMEOUT;
    }

    int64_t t0 = start_write_timing();
    size_t wr = fwrite(s_csv_row, 1, row_len, s_active_fp);
    int fl = wr == row_len ? fflush(s_active_fp) : -1;

    if (wr != row_len || fl != 0) {
        int err_no = errno;
        record_write_timing(t0);
        fclose(s_active_fp);
        s_active_fp = NULL;
        sdcard_logger_unlock();

        if (err_no == ENOSPC) {
            // Evitar concatenar una fila nueva con la escritura parcial tras liberar espacio.
            s_active_idx++;
            s_sd_full = true;
            s_sd_err_evt = true;
            ESP_LOGE(TAG, "SD sin espacio (ENOSPC) al escribir seq=%lu.", (unsigned long)seq);
            return ESP_ERR_NO_MEM;
        }

        ESP_LOGW(TAG, "Fallo de E/S en SD (errno=%d). Marcando SD desmontada.", err_no);
        sdcard_logger_mark_unmounted();
        s_sd_err_evt = true;
        return ESP_FAIL;
    }

    s_active_size   += (uint32_t)row_len;
    s_unfsynced_cnt += 1U;
    s_sd_appends++;

    int64_t now_us = esp_timer_get_time();
    bool do_fsync = (s_unfsynced_cnt >= OUTBOX_FSYNC_LINES) ||
                    ((now_us - s_last_fsync_us) >= OUTBOX_FSYNC_US);

    if (do_fsync) {
        if (sync_active_file() == 0) {
            s_unfsynced_cnt = 0;
            s_last_fsync_us = esp_timer_get_time();
        }
    }

    record_write_timing(t0);
    sdcard_logger_unlock();
    return ESP_OK;
}

/**
 * @brief Vuelca mensajes retenidos en el anillo RAM hacia la SD en orden tras remontar.
 */
static void drain_ram_ring_to_sd_locked(void)
{
    if (s_ring_cnt == 0 || !sdcard_logger_is_mounted() || s_sd_full) return;

    ESP_LOGI(TAG, "Volcando %u mensajes del anillo RAM hacia MicroSD...", (unsigned)s_ring_cnt);
    while (s_ring_cnt > 0 && sdcard_logger_is_mounted() && !s_sd_full) {
        store_msg_t *front = &s_ram_ring[s_ring_tail];
        if (front->len && write_line_to_sd_locked(front->json, front->len, front->seq) != ESP_OK) {
            break;
        }
        s_ring_tail = (s_ring_tail + 1U) % DATA_STORE_RAM_RING_CAP;
        s_ring_cnt--;
    }
}

/**
 * @brief Escanea el directorio /sdcard/outbox al iniciar o remontar para encontrar max_seq y último archivo.
 */
static void scan_sd_on_mount_locked(uint32_t *out_max_seq)
{
    uint32_t max_seq = 0;
    outbox_file_info_t last_info = {0};
    bool scanned = false;
    bool saved_file_found = false;
    bool saved_position_matches = false;
    uint64_t media_id = 0;
    s_media_id = 0;
    s_media_epoch++;
    s_sd_ack = (data_store_delivery_t){0};
    s_pending_sd_acks = 0;
    s_retention_after_idx = 0;
    s_active_idx = 0;

    if (sdcard_logger_lock(pdMS_TO_TICKS(300))) {
        media_id = sdcard_logger_media_id_locked();
        DIR *dir = media_id && ensure_outbox_dir() == ESP_OK ? opendir(OUTBOX_DIR) : NULL;
        if (dir) {
            struct dirent *ent;
            while (true) {
                errno = 0;
                ent = readdir(dir);
                if (!ent) {
                    scanned = errno == 0;
                    break;
                }
                uint32_t idx;
                bool csv;
                if (!parse_outbox_filename(ent->d_name, &idx, &csv)) continue;
                if (csv) {
                    // Un índice físico debe designar un único archivo para validar el checkpoint.
                    char legacy[64];
                    struct stat st;
                    make_outbox_path(idx, false, legacy, sizeof(legacy));
                    if (stat(legacy, &st) == 0 || errno != ENOENT) {
                        ESP_LOGW(TAG, "Índice de outbox ambiguo o inaccesible: %lu", (unsigned long)idx);
                        break;
                    }
                }
                outbox_file_info_t info;
                if (!inspect_outbox_file(idx, csv, &info)) break;
                if (info.max_seq > max_seq) max_seq = info.max_seq;
                if (idx > last_info.idx) last_info = info;
                if (idx == s_saved_ack.file_idx) {
                    saved_file_found = true;
                    saved_position_matches = info.saved_position_matches;
                }
            }
            closedir(dir);
        }
        sdcard_logger_unlock();
    }

    if (out_max_seq) *out_max_seq = max_seq;
    if (!scanned) {
        ESP_LOGW(TAG, "No se pudo enumerar el outbox SD; se conserva y se reintentará el montaje.");
        sdcard_logger_mark_unmounted();
        s_sd_err_evt = true;
        return;
    }

    s_media_id = media_id;
    if (media_id == s_saved_ack.media_id && s_saved_ack.file_idx <= last_info.idx &&
        (!saved_file_found || saved_position_matches)) {
        s_sd_ack = (data_store_delivery_t){
            .seq = s_saved_ack.seq, .media_epoch = s_media_epoch,
            .file_idx = s_saved_ack.file_idx, .end_offset = s_saved_ack.offset,
        };
    }
    ESP_LOGI(TAG, "Outbox SD: montaje=%lu max_seq=%lu posición=%lu:%lu (seq=%lu)",
             (unsigned long)s_media_epoch, (unsigned long)max_seq, (unsigned long)s_sd_ack.file_idx,
             (unsigned long)s_sd_ack.end_offset, (unsigned long)s_sd_ack.seq);

    uint32_t day_now = current_utc_day();
    uint32_t last_day = last_info.last_ts > 0 ? (uint32_t)(last_info.last_ts / 86400LL) : day_now;
    bool can_append = last_info.is_csv && (last_info.size_bytes == 0 || last_info.ends_with_newline) &&
                      last_info.size_bytes < OUTBOX_MAX_FILE_BYTES && (day_now == 0 || last_day == day_now);
    uint32_t active_idx = can_append ? last_info.idx : last_info.idx + 1U;
    if (open_outbox_file(active_idx, day_now) != ESP_OK) {
        ESP_LOGW(TAG, "No se pudo abrir el outbox activo; se conserva el contenido de la SD.");
        sdcard_logger_mark_unmounted();
        s_sd_err_evt = true;
    }
}

/* =========================================================================
 * Tarea de escritura en SD (Core 1, Pri 1, 5632 B)
 * ========================================================================= */
static void store_writer_task(void *pvParameters)
{
    ESP_LOGI(TAG, "store_writer_task iniciada (Core 1, Pri 1).");
    int64_t last_remount_us   = esp_timer_get_time();
    int64_t last_retention_us = last_remount_us;
    store_msg_t msg;

    while (1) {
        if (xQueueReceive(s_write_queue, &msg, pdMS_TO_TICKS(500)) == pdPASS) {
            data_store_append(msg.json, msg.seq);
            // Vaciar ráfaga pendiente sin demora
            while (xQueueReceive(s_write_queue, &msg, 0) == pdPASS) {
                data_store_append(msg.json, msg.seq);
            }
        }

        int64_t now_us = esp_timer_get_time();

        // 1. Reintentar montaje cada 10 s si la SD está caída (sin reiniciar)
        if (!sdcard_logger_is_mounted()) {
            if (s_prev_sd_ok) {
                s_prev_sd_ok = false;
                s_sd_err_evt = true;
            }
            if ((now_us - last_remount_us) >= OUTBOX_REMOUNT_US &&
                xSemaphoreTake(s_store_mutex, pdMS_TO_TICKS(300)) == pdTRUE) {
                last_remount_us = now_us;
                maybe_persist_sd_ack(true);
                bool can_remount = sdcard_logger_lock(pdMS_TO_TICKS(150));
                if (can_remount) {
                    close_active_file();
                    sdcard_logger_unlock();
                }
                if (can_remount && sdcard_logger_remount() == ESP_OK) {
                    s_remount_count++;
                    s_free_pct_valid = false;
                    s_sd_full    = false;
                    s_prev_sd_ok = true;

                    uint32_t sd_max_seq = 0;
                    scan_sd_on_mount_locked(&sd_max_seq);
                    if (xSemaphoreTake(s_seq_mutex, portMAX_DELAY) == pdTRUE) {
                        if (sd_max_seq > s_seq_counter) s_seq_counter = sd_max_seq;
                        xSemaphoreGive(s_seq_mutex);
                    }
                    drain_ram_ring_to_sd_locked();
                }
                xSemaphoreGive(s_store_mutex);
            }
        } else {
            s_prev_sd_ok = true;
        }

        // 2. fsync por tiempo (5 s) si quedaron líneas sin sincronizar
        if (s_store_mutex && xSemaphoreTake(s_store_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            if (s_active_fp != NULL && s_unfsynced_cnt > 0 &&
                (now_us - s_last_fsync_us) >= OUTBOX_FSYNC_US) {
                if (sdcard_logger_lock(pdMS_TO_TICKS(150))) {
                    int64_t t0 = start_write_timing();
                    fflush(s_active_fp);
                    if (sync_active_file() == 0) {
                        s_unfsynced_cnt = 0;
                        s_last_fsync_us = esp_timer_get_time();
                    }
                    record_write_timing(t0);
                    sdcard_logger_unlock();
                }
            }

            // 3. Persistir la posición confirmada en SD por lotes
            maybe_persist_sd_ack(false);

            // 4. Retención cada 60 s
            if ((now_us - last_retention_us) >= OUTBOX_RETENTION_US) {
                last_retention_us = now_us;
                run_retention_check();
                if (s_sd_full == false && s_ring_cnt > 0) {
                    drain_ram_ring_to_sd_locked();
                }
            }

            xSemaphoreGive(s_store_mutex);
        }
    }
}

/* =========================================================================
 * API Pública
 * ========================================================================= */
esp_err_t data_store_init(void)
{
    if (s_store_mutex == NULL) s_store_mutex = xSemaphoreCreateMutex();
    if (s_seq_mutex   == NULL) s_seq_mutex   = xSemaphoreCreateMutex();
    if (s_write_queue == NULL) {
        s_write_queue = xQueueCreate(DATA_STORE_QUEUE_DEPTH, sizeof(store_msg_t));
    }
    if (!s_store_mutex || !s_seq_mutex || !s_write_queue) {
        ESP_LOGE(TAG, "Error creando primitivas FreeRTOS de data_store.");
        return ESP_ERR_NO_MEM;
    }

    // Cargar pistas persistentes de NVS
    uint32_t seq_hint = 0;
    uint32_t ack_nvs  = 0;
    esp_err_t err = nvs_load_u32(NVS_KEY_SEQ_HINT, &seq_hint);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return err;
    err = nvs_load_u32(NVS_KEY_ACK_SEQ, &ack_nvs);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return err;
    err = load_ack_position(&s_saved_ack);
    if (err != ESP_OK) {
        s_saved_ack = (store_ack_position_t){0};
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "Posición ACK no utilizable (%s); se reproducirá la SD.", esp_err_to_name(err));
        }
    }

    s_nvs_seq_saved   = seq_hint;
    s_legacy_ack_seq  = ack_nvs;
    s_ack_seq         = s_saved_ack.confirmed_max_seq > ack_nvs ? s_saved_ack.confirmed_max_seq : ack_nvs;
    s_last_ack_nvs_us = esp_timer_get_time();

    uint32_t max_sd_seq = 0;
    s_prev_sd_ok = sdcard_logger_is_mounted();
    if (s_prev_sd_ok) {
        scan_sd_on_mount_locked(&max_sd_seq);
        run_retention_check();
    } else {
        s_sd_err_evt = true;
    }

    uint32_t base = (max_sd_seq > seq_hint) ? max_sd_seq : seq_hint;
    if (ack_nvs > base) base = ack_nvs;
    if (s_saved_ack.confirmed_max_seq > base) base = s_saved_ack.confirmed_max_seq;
    s_seq_counter = base;

    ESP_LOGI(TAG, "data_store listo: seq_hint=%lu, max_sd_seq=%lu, siguiente=%lu, ack legado=%lu, ack_seq=%lu",
             (unsigned long)seq_hint, (unsigned long)max_sd_seq,
             (unsigned long)(s_seq_counter < UINT32_MAX ? s_seq_counter + 1U : 0U),
             (unsigned long)s_legacy_ack_seq, (unsigned long)s_ack_seq);

    BaseType_t ret = xTaskCreatePinnedToCore(
        store_writer_task,
        "store_writer",
        5632,
        NULL,
        1,
        &s_writer_task,
        1
    );
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "No se pudo crear store_writer_task.");
        return ESP_FAIL;
    }

    return ESP_OK;
}

uint32_t data_store_next_seq(void)
{
    s_generated_count++;
    uint32_t next = 0;
    if (s_seq_mutex && xSemaphoreTake(s_seq_mutex, portMAX_DELAY) == pdTRUE) {
        if (s_seq_counter != UINT32_MAX) next = ++s_seq_counter;
        xSemaphoreGive(s_seq_mutex);
    }
    if (!next) {
        s_generation_drops++;
        ESP_LOGE(TAG, "No hay otra secuencia disponible; se conserva el contador.");
    }
    return next;
}

uint32_t data_store_latest_seq(void)
{
    return s_seq_counter;
}

void data_store_note_serialization_drop(void)
{
    s_generation_drops++;
}

uint32_t data_store_write_epoch(void)
{
    return s_write_epoch;
}

esp_err_t data_store_enqueue(const char *line, uint32_t seq)
{
    if (!s_write_queue || !line || !seq) {
        s_generation_drops++;
        return ESP_ERR_INVALID_ARG;
    }
    size_t slen = strnlen(line, DATA_STORE_MAX_LINE_LEN);
    if (slen == 0 || slen >= DATA_STORE_MAX_LINE_LEN) {
        s_generation_drops++;
        return ESP_ERR_INVALID_SIZE;
    }

    int64_t sample_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_sample_ts_mux);
    s_sample_ts[s_sample_ts_idx] = (sample_ts_entry_t){ .seq = seq, .sample_us = sample_us };
    s_sample_ts_idx = (s_sample_ts_idx + 1U) % SAMPLE_HISTORY_CAP;
    portEXIT_CRITICAL(&s_sample_ts_mux);

    store_msg_t msg;
    msg.seq = seq;
    msg.len = (uint16_t)slen;
    memcpy(msg.json, line, slen);
    msg.json[slen] = '\0';

    if (xQueueSend(s_write_queue, &msg, 0) != pdPASS) {
        s_dropped_count++;
        ESP_LOGW(TAG, "Cola store_writer llena — seq=%lu descartado.", (unsigned long)seq);
        return ESP_ERR_TIMEOUT;
    }
    s_enqueued_count++;
    return ESP_OK;
}

esp_err_t data_store_append(const char *line, uint32_t seq)
{
    if (!line || !s_store_mutex) return ESP_ERR_INVALID_ARG;
    size_t slen = strnlen(line, DATA_STORE_MAX_LINE_LEN);
    if (slen == 0 || slen >= DATA_STORE_MAX_LINE_LEN) return ESP_ERR_INVALID_SIZE;
    if (xSemaphoreTake(s_store_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    uint16_t len16 = (uint16_t)slen;

    esp_err_t res = ESP_OK;
    if (sdcard_logger_is_mounted() && !s_sd_full) {
        // Si había datos pendientes en anillo RAM, vaciar primero para conservar orden
        if (s_ring_cnt > 0) {
            drain_ram_ring_to_sd_locked();
        }
        if (s_ring_cnt == 0 && !s_sd_full) {
            res = write_line_to_sd_locked(line, len16, seq);
            if (res != ESP_OK) {
                res = ram_ring_push(line, len16, seq);
            }
        } else {
            res = ram_ring_push(line, len16, seq);
        }
    } else {
        res = ram_ring_push(line, len16, seq);
    }

    maybe_persist_seq_hint(seq, false);

    xSemaphoreGive(s_store_mutex);
    return res;
}

static esp_err_t peek_sd_file(uint32_t idx, uint32_t offset, bool allow_missing,
                              char *buf, size_t cap, data_store_delivery_t *out)
{
    char path[64];
    bool csv;
    if (!resolve_outbox_path(idx, path, sizeof(path), &csv)) return ESP_FAIL;
    FILE *file = fopen(path, "r");
    if (!file) return allow_missing && errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;

    esp_err_t result = ESP_ERR_NOT_FOUND;
    char line[OUTBOX_READ_BUFFER_LEN];
    if (offset == 0 || fseek(file, (long)offset, SEEK_SET) == 0) {
        while (read_outbox_line(file, csv, line, NULL)) {
            uint32_t seq;
            if (!parse_json_u32(line, "\"seq\":", &seq) || seq <= s_legacy_ack_seq) continue;
            size_t len = strlen(line);
            long end = ftell(file);
            if (end <= 0) {
                result = ESP_FAIL;
            } else if (len >= cap) {
                result = ESP_ERR_INVALID_SIZE;
            } else {
                memcpy(buf, line, len + 1U);
                *out = (data_store_delivery_t){
                    .seq = seq, .media_epoch = s_media_epoch, .file_idx = idx,
                    .end_offset = (uint32_t)end,
                };
                result = ESP_OK;
            }
            break;
        }
        if (ferror(file)) result = ESP_FAIL;
    } else {
        result = ESP_FAIL;
    }
    fclose(file);
    return result;
}

static bool position_after(const data_store_delivery_t *left, const data_store_delivery_t *right)
{
    return left->file_idx > right->file_idx ||
           (left->file_idx == right->file_idx && left->end_offset > right->end_offset);
}

static esp_err_t peek_sd_locked(const data_store_delivery_t *after, char *buf, size_t cap,
                                data_store_delivery_t *out)
{
    const data_store_delivery_t *start = &s_sd_ack;
    if (after && after->media_epoch == s_media_epoch && position_after(after, start)) start = after;

    uint32_t file_idx = start->file_idx;
    if (file_idx) {
        bool allow_missing = s_saved_ack.media_id == s_media_id && file_idx <= s_saved_ack.file_idx;
        esp_err_t result = peek_sd_file(file_idx, start->end_offset, allow_missing, buf, cap, out);
        if (result != ESP_ERR_NOT_FOUND || file_idx == s_active_idx) return result;
    }

    uint32_t indices[FILE_INDEX_BATCH];
    int count;
    while ((count = list_outbox_indices(file_idx, indices)) > 0) {
        for (int i = 0; i < count; i++) {
            esp_err_t result = peek_sd_file(indices[i], 0, false, buf, cap, out);
            if (result != ESP_ERR_NOT_FOUND) return result;
        }
        file_idx = indices[count - 1];
        if (count < FILE_INDEX_BATCH) break;
    }
    return count < 0 ? ESP_FAIL : ESP_ERR_NOT_FOUND;
}

esp_err_t data_store_peek_pending(const data_store_delivery_t *after_sd, uint32_t after_ram_seq,
                                 char *buf, size_t cap, data_store_delivery_t *out)
{
    if (!buf || !cap || !out || !s_store_mutex) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(s_store_mutex, pdMS_TO_TICKS(150)) != pdTRUE) return ESP_ERR_TIMEOUT;

    *out = (data_store_delivery_t){0};
    esp_err_t result = ESP_ERR_NOT_FOUND;
    if (s_media_id && sdcard_logger_is_mounted()) {
        if (sdcard_logger_lock(pdMS_TO_TICKS(150))) {
            if (sdcard_logger_media_id_locked() == s_media_id) {
                result = peek_sd_locked(after_sd, buf, cap, out);
            }
            if (result == ESP_FAIL) {
                ESP_LOGW(TAG, "Fallo de lectura del outbox; se preserva la posición SD y se reintentará el montaje.");
                sdcard_logger_mark_unmounted();
                s_sd_err_evt = true;
            }
            sdcard_logger_unlock();
        } else {
            result = ESP_ERR_TIMEOUT;
        }
    }

    if (result == ESP_ERR_NOT_FOUND) {
        for (size_t i = 0; i < s_ring_cnt; i++) {
            const store_msg_t *msg = &s_ram_ring[(s_ring_tail + i) % DATA_STORE_RAM_RING_CAP];
            if (!msg->len || msg->seq <= after_ram_seq) continue;
            if (msg->len >= cap) {
                result = ESP_ERR_INVALID_SIZE;
            } else {
                memcpy(buf, msg->json, msg->len + 1U);
                out->seq = msg->seq;
                result = ESP_OK;
            }
            break;
        }
    }

    // Reservar antes de transmitir para evitar reutilizar un seq tras un corte
    // entre la recepción en el broker y el próximo guardado de NVS/SD.
    if (result == ESP_OK && out->seq > s_nvs_seq_saved) {
        uint32_t reserve = out->seq <= UINT32_MAX - 31U ? out->seq + 31U : UINT32_MAX;
        result = nvs_save_u32(NVS_KEY_SEQ_HINT, reserve);
        if (result == ESP_OK) {
            s_nvs_seq_saved = reserve;
        } else {
            ESP_LOGW(TAG, "No se pudo reservar seq=%lu en NVS: %s",
                     (unsigned long)out->seq, esp_err_to_name(result));
        }
    }

    xSemaphoreGive(s_store_mutex);
    return result;
}

esp_err_t data_store_mark_acked(const data_store_delivery_t *record)
{
    if (!record || !record->seq || !s_store_mutex) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(s_store_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    esp_err_t result = ESP_OK;
    if (record->seq > s_ack_seq) s_ack_seq = record->seq;
    if (record->file_idx) {
        if (record->media_epoch != s_media_epoch) {
            result = ESP_ERR_INVALID_STATE;
        } else if (position_after(record, &s_sd_ack)) {
            s_sd_ack = *record;
            s_pending_sd_acks++;
        }
    } else {
        for (size_t i = 0; i < s_ring_cnt; i++) {
            store_msg_t *msg = &s_ram_ring[(s_ring_tail + i) % DATA_STORE_RAM_RING_CAP];
            if (msg->len && msg->seq == record->seq) {
                msg->len = 0;
                break;
            }
        }
        while (s_ring_cnt && !s_ram_ring[s_ring_tail].len) {
            s_ring_tail = (s_ring_tail + 1U) % DATA_STORE_RAM_RING_CAP;
            s_ring_cnt--;
        }
    }

    xSemaphoreGive(s_store_mutex);
    return result;
}

uint32_t data_store_get_ack_seq(void)
{
    return s_ack_seq;
}

static bool read_stats(data_store_stats_t *out_stats, TickType_t seq_wait, TickType_t store_wait)
{
    if (!out_stats) return false;
    memset(out_stats, 0, sizeof(*out_stats));

    if (s_seq_mutex && xSemaphoreTake(s_seq_mutex, seq_wait) == pdTRUE) {
        out_stats->seq_current = s_seq_counter;
        xSemaphoreGive(s_seq_mutex);
    }

    if (s_store_mutex && xSemaphoreTake(s_store_mutex, store_wait) == pdTRUE) {
        out_stats->ack_seq       = s_ack_seq;
        out_stats->write_count   = s_write_count;
        out_stats->write_us_avg  = (s_write_count > 0) ? (uint32_t)(s_write_us_sum / s_write_count) : 0;
        out_stats->write_us_max  = s_write_us_max;
        out_stats->ram_ring_used = (uint32_t)s_ring_cnt;
        out_stats->dropped_count = s_dropped_count;
        out_stats->remount_count = s_remount_count;
        out_stats->generated_count = s_generated_count;
        out_stats->enqueued_count = s_enqueued_count;
        out_stats->generation_drops = s_generation_drops;
        out_stats->sd_appends = s_sd_appends;
        out_stats->fsync_errors = s_fsync_errors;
        bool mounted = sdcard_logger_is_mounted();
        out_stats->sd_available  = mounted && !s_sd_full;
        out_stats->sd_full       = s_sd_full;
        out_stats->free_pct_valid = mounted && s_free_pct_valid;
        out_stats->free_pct      = s_last_free_pct;
        xSemaphoreGive(s_store_mutex);
        return true;
    }
    return false;
}

void data_store_stats(data_store_stats_t *out_stats)
{
    read_stats(out_stats, pdMS_TO_TICKS(30), pdMS_TO_TICKS(50));
}

bool data_store_try_stats(data_store_stats_t *out_stats)
{
    return read_stats(out_stats, 0, 0);
}

bool data_store_consume_sd_error(void)
{
    return atomic_exchange(&s_sd_err_evt, false);
}

void data_store_flush(void)
{
    if (!s_store_mutex) return;
    if (xSemaphoreTake(s_store_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        if (sdcard_logger_lock(pdMS_TO_TICKS(200))) {
            close_active_file();
            sdcard_logger_unlock();
        }
        if (xSemaphoreTake(s_seq_mutex, portMAX_DELAY) == pdTRUE) {
            uint32_t seq = s_seq_counter;
            xSemaphoreGive(s_seq_mutex);
            maybe_persist_seq_hint(seq, true);
        }
        maybe_persist_sd_ack(true);
        xSemaphoreGive(s_store_mutex);
    }
}

TaskHandle_t data_store_get_writer_task_handle(void)
{
    return s_writer_task;
}

int64_t data_store_get_sample_time_us(uint32_t seq)
{
    int64_t sample_us = 0;
    portENTER_CRITICAL(&s_sample_ts_mux);
    for (size_t i = 0; i < SAMPLE_HISTORY_CAP; i++) {
        if (s_sample_ts[i].seq == seq) {
            sample_us = s_sample_ts[i].sample_us;
            break;
        }
    }
    portEXIT_CRITICAL(&s_sample_ts_mux);
    return sample_us;
}
