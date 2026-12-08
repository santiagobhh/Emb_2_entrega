/**
 * @file rtc_ds3231.c
 * @brief Implementación del driver I2C para el RTC DS3231 (almacenamiento en UTC + OSF).
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 */

#include <stdio.h>
#include <string.h>
#include "rtc_ds3231.h"
#include "i2c_bus_manager.h"
#include "config_pins.h"
#include "esp_log.h"

#define DS3231_REG_SECONDS   0x00
#define DS3231_REG_STATUS    0x0F
#define DS3231_REG_TEMP      0x11
#define DS3231_STATUS_OSF    0x80  ///< Bit 7: Oscillator Stop Flag

static const char *TAG = "DS3231";
static i2c_master_dev_handle_t s_ds3231_dev = NULL;
static bool s_ds3231_available = false;

static inline uint8_t bcd_to_dec(uint8_t val)
{
    return ((val >> 4) * 10) + (val & 0x0F);
}

static bool valid_bcd(uint8_t value)
{
    return (value >> 4) <= 9 && (value & 0x0F) <= 9;
}

static inline uint8_t dec_to_bcd(uint8_t val)
{
    return (uint8_t)(((val / 10) << 4) | (val % 10));
}

static bool is_leap_year(int year)
{
    return ((year % 4 == 0) && (year % 100 != 0)) || (year % 400 == 0);
}

static bool validate_utc_fields(int year, int month, int day, int hour, int min, int sec)
{
    if (year < 2024 || year > 2099) return false;
    if (month < 1 || month > 12) return false;
    if (hour < 0 || hour > 23) return false;
    if (min < 0 || min > 59) return false;
    if (sec < 0 || sec > 59) return false;

    static const int days_in_month[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int max_day = days_in_month[month - 1];
    if (month == 2 && is_leap_year(year)) {
        max_day = 29;
    }
    if (day < 1 || day > max_day) return false;

    return true;
}

esp_err_t rtc_ds3231_init(void)
{
    if (i2c_bus_manager_init() != ESP_OK) {
        return ESP_FAIL;
    }

    i2c_master_bus_handle_t bus = i2c_bus_manager_get_handle();
    if (bus == NULL) return ESP_FAIL;

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = DS3231_I2C_ADDR,
        .scl_speed_hz    = 100000,
    };

    i2c_master_dev_handle_t temp_dev = NULL;
    if (i2c_master_bus_add_device(bus, &dev_cfg, &temp_dev) != ESP_OK) {
        s_ds3231_available = false;
        return ESP_FAIL;
    }

    uint8_t reg = DS3231_REG_SECONDS;
    uint8_t sec_byte = 0;
    if (i2c_master_transmit_receive(temp_dev, &reg, 1, &sec_byte, 1, 50) == ESP_OK) {
        s_ds3231_dev = temp_dev;
        s_ds3231_available = true;
        ESP_LOGI(TAG, ">>> RELOJ EN TIEMPO REAL RTC DS3231 DETECTADO EN 0x%02X <<<", DS3231_I2C_ADDR);
        return ESP_OK;
    }

    i2c_master_bus_rm_device(temp_dev);
    s_ds3231_available = false;
    ESP_LOGW(TAG, "[DS3231] No respondió en dirección 0x%02X.", DS3231_I2C_ADDR);
    return ESP_ERR_NOT_FOUND;
}

esp_err_t rtc_ds3231_read_utc(struct tm *out_tm, bool *out_osf_set)
{
    if (out_osf_set) *out_osf_set = true;
    if (!s_ds3231_available || s_ds3231_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    // Leer flag OSF en registro 0x0F
    uint8_t reg_status = DS3231_REG_STATUS;
    uint8_t status_val = 0;
    esp_err_t ret = i2c_master_transmit_receive(s_ds3231_dev, &reg_status, 1, &status_val, 1, 50);
    if (ret != ESP_OK) {
        return ret;
    }
    bool osf = (status_val & DS3231_STATUS_OSF) != 0;
    if (out_osf_set) *out_osf_set = osf;

    // Leer registros de tiempo 0x00..0x06
    uint8_t reg_start = DS3231_REG_SECONDS;
    uint8_t rtc_buf[7];
    ret = i2c_master_transmit_receive(s_ds3231_dev, &reg_start, 1, rtc_buf, sizeof(rtc_buf), 50);
    if (ret != ESP_OK) {
        return ret;
    }

    bool mode_12h = (rtc_buf[2] & 0x40) != 0;
    uint8_t sec_bcd = rtc_buf[0] & 0x7F;
    uint8_t min_bcd = rtc_buf[1] & 0x7F;
    uint8_t hour_bcd = rtc_buf[2] & (mode_12h ? 0x1F : 0x3F);
    uint8_t day_bcd = rtc_buf[4] & 0x3F;
    uint8_t month_bcd = rtc_buf[5] & 0x1F;
    if (!valid_bcd(sec_bcd) || !valid_bcd(min_bcd) || !valid_bcd(hour_bcd) ||
        !valid_bcd(day_bcd) || !valid_bcd(month_bcd) || !valid_bcd(rtc_buf[6]) ||
        (rtc_buf[5] & 0x80)) {
        ESP_LOGW(TAG, "Fecha/hora DS3231 con BCD inválido o fuera del siglo admitido");
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t sec = bcd_to_dec(sec_bcd);
    uint8_t min = bcd_to_dec(min_bcd);

    // Soportar lectura tanto de modo 24h como 12h si fue programado externamente
    uint8_t hour = 0;
    if (mode_12h) {
        uint8_t h12 = bcd_to_dec(hour_bcd);
        if (h12 < 1 || h12 > 12) {
            ESP_LOGW(TAG, "Hora DS3231 inválida en modo 12 h: %u", (unsigned)h12);
            return ESP_ERR_INVALID_RESPONSE;
        }
        bool pm = (rtc_buf[2] & 0x20) != 0;
        if (h12 == 12) {
            hour = pm ? 12 : 0;
        } else {
            hour = pm ? (uint8_t)(h12 + 12) : h12;
        }
    } else {
        hour = bcd_to_dec(hour_bcd);
    }

    uint8_t date  = bcd_to_dec(day_bcd);
    uint8_t month = bcd_to_dec(month_bcd);
    uint16_t year = 2000 + bcd_to_dec(rtc_buf[6]);

    if (!validate_utc_fields(year, month, date, hour, min, sec)) {
        ESP_LOGW(TAG, "Fecha/hora DS3231 fuera de rango plausible: %04d-%02d-%02d %02d:%02d:%02d",
                 year, month, date, hour, min, sec);
        return ESP_ERR_INVALID_RESPONSE;
    }

    if (out_tm) {
        memset(out_tm, 0, sizeof(*out_tm));
        out_tm->tm_year = year - 1900;
        out_tm->tm_mon  = month - 1;
        out_tm->tm_mday = date;
        out_tm->tm_hour = hour;
        out_tm->tm_min  = min;
        out_tm->tm_sec  = sec;
        out_tm->tm_isdst = 0;
    }

    return ESP_OK;
}

esp_err_t rtc_ds3231_write_utc(const struct tm *utc_tm)
{
    if (!s_ds3231_available || s_ds3231_dev == NULL || utc_tm == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    int year  = utc_tm->tm_year + 1900;
    int month = utc_tm->tm_mon + 1;
    int day   = utc_tm->tm_mday;
    int hour  = utc_tm->tm_hour;
    int min   = utc_tm->tm_min;
    int sec   = utc_tm->tm_sec;

    if (!validate_utc_fields(year, month, day, hour, min, sec)) {
        return ESP_ERR_INVALID_ARG;
    }

    // DS3231 día de semana: 1..7 (tm_wday es 0..6)
    uint8_t wday = (uint8_t)((utc_tm->tm_wday >= 0 && utc_tm->tm_wday <= 6) ? (utc_tm->tm_wday + 1) : 1);

    uint8_t payload[8];
    payload[0] = DS3231_REG_SECONDS;
    payload[1] = dec_to_bcd((uint8_t)sec) & 0x7F;
    payload[2] = dec_to_bcd((uint8_t)min) & 0x7F;
    payload[3] = dec_to_bcd((uint8_t)hour) & 0x3F; // Bit 6 = 0 -> formato 24h
    payload[4] = dec_to_bcd(wday) & 0x07;
    payload[5] = dec_to_bcd((uint8_t)day) & 0x3F;
    payload[6] = dec_to_bcd((uint8_t)month) & 0x1F;
    payload[7] = dec_to_bcd((uint8_t)(year - 2000));

    esp_err_t ret = i2c_master_transmit(s_ds3231_dev, payload, sizeof(payload), 100);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Error escribiendo UTC en DS3231: %s", esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t rtc_ds3231_clear_osf(void)
{
    if (!s_ds3231_available || s_ds3231_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t reg_status = DS3231_REG_STATUS;
    uint8_t status_val = 0;
    esp_err_t ret = i2c_master_transmit_receive(s_ds3231_dev, &reg_status, 1, &status_val, 1, 50);
    if (ret != ESP_OK) {
        return ret;
    }

    if ((status_val & DS3231_STATUS_OSF) == 0) {
        return ESP_OK; // Ya estaba limpio
    }

    uint8_t wr[2] = { DS3231_REG_STATUS, (uint8_t)(status_val & ~DS3231_STATUS_OSF) };
    ret = i2c_master_transmit(s_ds3231_dev, wr, sizeof(wr), 50);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Error limpiando OSF en DS3231: %s", esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t rtc_ds3231_read(char *out_datetime, char *out_time, float *out_temp)
{
    if (!s_ds3231_available || s_ds3231_dev == NULL) {
        if (out_datetime) snprintf(out_datetime, 24, "----/--/-- --:--:--");
        if (out_time)     snprintf(out_time, 12, "--:--:--");
        if (out_temp)     *out_temp = 0.0f;
        return ESP_ERR_INVALID_STATE;
    }

    struct tm tm_utc;
    bool osf = true;
    esp_err_t ret = rtc_ds3231_read_utc(&tm_utc, &osf);
    if (ret != ESP_OK || osf) {
        if (out_datetime) snprintf(out_datetime, 24, "----/--/-- --:--:--");
        if (out_time)     snprintf(out_time, 12, "--:--:--");
        if (out_temp)     *out_temp = 0.0f;
        return (ret != ESP_OK) ? ret : ESP_ERR_INVALID_STATE;
    }

    if (out_datetime) {
        unsigned yr = (unsigned)(tm_utc.tm_year + 1900) % 10000U;
        unsigned mo = (unsigned)(tm_utc.tm_mon + 1) % 100U;
        unsigned da = (unsigned)tm_utc.tm_mday % 100U;
        unsigned hr = (unsigned)tm_utc.tm_hour % 100U;
        unsigned mi = (unsigned)tm_utc.tm_min % 100U;
        unsigned sc = (unsigned)tm_utc.tm_sec % 100U;
        snprintf(out_datetime, 24, "%04u/%02u/%02u %02u:%02u:%02u",
                 yr, mo, da, hr, mi, sc);
    }
    if (out_time) {
        unsigned hr = (unsigned)tm_utc.tm_hour % 100U;
        unsigned mi = (unsigned)tm_utc.tm_min % 100U;
        unsigned sc = (unsigned)tm_utc.tm_sec % 100U;
        snprintf(out_time, 12, "%02u:%02u:%02u", hr, mi, sc);
    }

    if (out_temp) {
        uint8_t reg_temp = DS3231_REG_TEMP;
        uint8_t temp_buf[2] = {0};
        if (i2c_master_transmit_receive(s_ds3231_dev, &reg_temp, 1, temp_buf, 2, 50) == ESP_OK) {
            int8_t t_msb = (int8_t)temp_buf[0];
            uint8_t t_lsb = temp_buf[1] >> 6;
            *out_temp = (float)t_msb + ((float)t_lsb * 0.25f);
        } else {
            *out_temp = 0.0f;
        }
    }

    return ESP_OK;
}

bool rtc_ds3231_is_available(void)
{
    return s_ds3231_available;
}

esp_err_t rtc_ds3231_read_diagnostics(bool *out_osf, float *out_temp_c)
{
    if (!out_osf || !out_temp_c) return ESP_ERR_INVALID_ARG;
    if (!s_ds3231_available || !s_ds3231_dev) return ESP_ERR_INVALID_STATE;

    // 0x0F: estado, 0x10: ajuste de envejecimiento, 0x11–0x12: temperatura.
    uint8_t start = DS3231_REG_STATUS;
    uint8_t data[4];
    esp_err_t err = i2c_master_transmit_receive(s_ds3231_dev, &start, 1, data, sizeof(data), 50);
    if (err != ESP_OK) return err;
    *out_osf = (data[0] & DS3231_STATUS_OSF) != 0;
    *out_temp_c = (float)(int8_t)data[2] + (data[3] >> 6) * 0.25f;
    return ESP_OK;
}
