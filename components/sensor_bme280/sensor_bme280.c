#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include "sensor_bme280.h"
#include "config_pins.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum {
    BME280_CHIP_ID = 0x60,
    BME280_REG_CAL_TP = 0x88,
    BME280_REG_CAL_H1 = 0xA1,
    BME280_REG_CAL_H2 = 0xE1,
    BME280_REG_ID = 0xD0,
    BME280_REG_RESET = 0xE0,
    BME280_REG_CTRL_HUM = 0xF2,
    BME280_REG_STATUS = 0xF3,
    BME280_REG_CTRL_MEAS = 0xF4,
    BME280_REG_CONFIG = 0xF5,
    BME280_REG_DATA = 0xF7,
    BME280_TIMEOUT_MS = 20,
};

static const char *TAG = "BME280";
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_device;
static struct {
    uint16_t t1, p1;
    int16_t t2, t3, p2, p3, p4, p5, p6, p7, p8, p9;
    uint8_t h1, h3;
    int16_t h2, h4, h5;
    int8_t h6;
} s_cal;

static uint16_t read_le16(const uint8_t *bytes)
{
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static int16_t signed_12bit(uint16_t value)
{
    return (int16_t)(value & 0x0800 ? value - 4096 : value);
}

static uint32_t read_adc20(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 12) | ((uint32_t)bytes[1] << 4) | (bytes[2] >> 4);
}

static esp_err_t read_registers(i2c_master_dev_handle_t device, uint8_t reg, uint8_t *data, size_t len)
{
    return i2c_master_transmit_receive(device, &reg, 1, data, len, BME280_TIMEOUT_MS);
}

static esp_err_t write_register(i2c_master_dev_handle_t device, uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(device, data, sizeof(data), BME280_TIMEOUT_MS);
}

static esp_err_t configure(i2c_master_dev_handle_t device)
{
    esp_err_t err = write_register(device, BME280_REG_RESET, 0xB6);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(10) + 1);

    uint8_t status;
    err = read_registers(device, BME280_REG_STATUS, &status, 1);
    if (err != ESP_OK) return err;
    if (status & 1) return ESP_ERR_TIMEOUT;

    uint8_t tp[24], h[7];
    err = read_registers(device, BME280_REG_CAL_TP, tp, sizeof(tp));
    if (err != ESP_OK) return err;
    err = read_registers(device, BME280_REG_CAL_H1, &s_cal.h1, 1);
    if (err != ESP_OK) return err;
    err = read_registers(device, BME280_REG_CAL_H2, h, sizeof(h));
    if (err != ESP_OK) return err;

    s_cal.t1 = read_le16(tp);
    s_cal.t2 = (int16_t)read_le16(tp + 2);
    s_cal.t3 = (int16_t)read_le16(tp + 4);
    s_cal.p1 = read_le16(tp + 6);
    s_cal.p2 = (int16_t)read_le16(tp + 8);
    s_cal.p3 = (int16_t)read_le16(tp + 10);
    s_cal.p4 = (int16_t)read_le16(tp + 12);
    s_cal.p5 = (int16_t)read_le16(tp + 14);
    s_cal.p6 = (int16_t)read_le16(tp + 16);
    s_cal.p7 = (int16_t)read_le16(tp + 18);
    s_cal.p8 = (int16_t)read_le16(tp + 20);
    s_cal.p9 = (int16_t)read_le16(tp + 22);
    s_cal.h2 = (int16_t)read_le16(h);
    s_cal.h3 = h[2];
    s_cal.h4 = signed_12bit(((uint16_t)h[3] << 4) | (h[4] & 0x0F));
    s_cal.h5 = signed_12bit(((uint16_t)h[5] << 4) | (h[4] >> 4));
    s_cal.h6 = (int8_t)h[6];
    if (!s_cal.t1 || s_cal.t1 == UINT16_MAX || !s_cal.p1 || s_cal.p1 == UINT16_MAX || !s_cal.h2) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    // Pausa de 500 ms y filtro ×4. ctrl_hum se aplica al escribir ctrl_meas.
    err = write_register(device, BME280_REG_CONFIG, (4 << 5) | (2 << 2));
    if (err != ESP_OK) return err;
    err = write_register(device, BME280_REG_CTRL_HUM, 1);
    if (err != ESP_OK) return err;
    // Modo normal con sobremuestreo ×1 de temperatura y ×4 de presión.
    return write_register(device, BME280_REG_CTRL_MEAS, (1 << 5) | (3 << 2) | 3);
}

esp_err_t sensor_bme280_init(void)
{
    if (s_device) return ESP_OK;

    if (!s_bus) {
        const i2c_master_bus_config_t bus_config = {
            .i2c_port = I2C_NUM_1,
            .sda_io_num = PIN_BME280_SDA,
            .scl_io_num = PIN_BME280_SCL,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        esp_err_t err = i2c_new_master_bus(&bus_config, &s_bus);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "No se pudo crear I2C1: %s", esp_err_to_name(err));
            return err;
        }
        ESP_LOGI(TAG, "I2C1 dedicado: SDA GPIO %d, SCL GPIO %d", PIN_BME280_SDA, PIN_BME280_SCL);
    }

    const uint8_t addresses[] = {0x76, 0x77};
    for (size_t i = 0; i < sizeof(addresses); i++) {
        if (i2c_master_probe(s_bus, addresses[i], BME280_TIMEOUT_MS) != ESP_OK) continue;
        const i2c_device_config_t config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addresses[i],
            .scl_speed_hz = 100000,
        };
        i2c_master_dev_handle_t device;
        esp_err_t err = i2c_master_bus_add_device(s_bus, &config, &device);
        if (err != ESP_OK) return err;

        uint8_t id;
        err = read_registers(device, BME280_REG_ID, &id, 1);
        if (err == ESP_OK && id == BME280_CHIP_ID) {
            err = configure(device);
            if (err == ESP_OK) {
                s_device = device;
                ESP_LOGI(TAG, "BME280 detectado en 0x%02X (ID 0x60)", (unsigned)addresses[i]);
                return ESP_OK;
            }
        } else if (err == ESP_OK) {
            ESP_LOGW(TAG, "ID 0x%02X en 0x%02X, se esperaba un BME280 (0x60)",
                     (unsigned)id, (unsigned)addresses[i]);
            err = ESP_ERR_INVALID_RESPONSE;
        }
        ESP_LOGW(TAG, "No se inicializó 0x%02X: %s", (unsigned)addresses[i], esp_err_to_name(err));
        i2c_master_bus_rm_device(device);
    }
    ESP_LOGI(TAG, "BME280 no disponible en 0x76 ni 0x77");
    return ESP_ERR_NOT_FOUND;
}

esp_err_t sensor_bme280_read(bme280_sample_t *sample)
{
    if (!sample) return ESP_ERR_INVALID_ARG;
    if (!s_device) return ESP_ERR_INVALID_STATE;

    uint8_t data[8];
    esp_err_t err = read_registers(s_device, BME280_REG_DATA, data, sizeof(data));
    if (err != ESP_OK) return err;

    uint32_t raw_p = read_adc20(data), raw_t = read_adc20(data + 3);
    uint16_t raw_h = ((uint16_t)data[6] << 8) | data[7];
    if ((!raw_p && !raw_t) || raw_p == 0x80000 || raw_t == 0x80000) return ESP_ERR_INVALID_RESPONSE;

    // Compensación con los coeficientes de fábrica, apéndice 8.1 de Bosch.
    double dt = raw_t / 131072.0 - s_cal.t1 / 8192.0;
    double temp_scaled = 8.0 * dt * s_cal.t2 + dt * dt * s_cal.t3;
    int32_t fine_temp = (int32_t)temp_scaled;
    double temp = temp_scaled / 5120.0;

    double base = fine_temp / 2.0 - 64000.0;
    double offset = base * base * s_cal.p6 / 32768.0 + 2.0 * base * s_cal.p5;
    offset = offset / 4.0 + s_cal.p4 * 65536.0;
    double gain = (s_cal.p3 * base * base / 524288.0 + s_cal.p2 * base) / 524288.0;
    gain = (1.0 + gain / 32768.0) * s_cal.p1;
    if (gain <= 0.0) return ESP_ERR_INVALID_RESPONSE;

    double pressure = (1048576.0 - raw_p - offset / 4096.0) * 6250.0 / gain;
    pressure += (s_cal.p9 * pressure * pressure / 2147483648.0 +
                 s_cal.p8 * pressure / 32768.0 + s_cal.p7) / 16.0;
    if (temp < -40.0 || temp > 85.0 || pressure < 30000.0 || pressure > 110000.0) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    double dh = fine_temp - 76800.0;
    double humidity_offset = 64.0 * s_cal.h4 + dh * s_cal.h5 / 16384.0;
    double humidity_gain = 1.0 + s_cal.h6 * dh / 67108864.0 * (1.0 + s_cal.h3 * dh / 67108864.0);
    double humidity = (raw_h - humidity_offset) * (s_cal.h2 / 65536.0) * humidity_gain;
    humidity *= 1.0 - s_cal.h1 * humidity / 524288.0;

    *sample = (bme280_sample_t){
        .temp_c = (float)temp,
        .pressure_hpa = (float)(pressure / 100.0),
        .humidity_pct = (float)fmin(100.0, fmax(0.0, humidity)),
    };
    return ESP_OK;
}
