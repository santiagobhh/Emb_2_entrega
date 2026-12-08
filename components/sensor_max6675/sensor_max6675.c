/**
 * @file sensor_max6675.c
 * @brief Implementación del driver SPI para la termocupla MAX6675.
 * @author Sistema de Tostión de Café IoT
 * @date 2026
 */

#include "sensor_max6675.h"
#include "driver/spi_master.h"
#include "config_pins.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "MAX6675";
static spi_device_handle_t s_max6675_dev = NULL;
static bool s_max6675_available = false;

esp_err_t sensor_max6675_init(void)
{
    if (s_max6675_dev != NULL) return ESP_OK;

    const spi_bus_config_t bus_cfg = {
        .sclk_io_num = PIN_MAX6675_SCLK,
        .miso_io_num = PIN_MAX6675_MISO,
        .mosi_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .data4_io_num = -1,
        .data5_io_num = -1,
        .data6_io_num = -1,
        .data7_io_num = -1,
    };
    esp_err_t ret = spi_bus_initialize(MAX6675_SPI_HOST, &bus_cfg, SPI_DMA_DISABLED);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "No se pudo inicializar SPI3: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "Registrando MAX6675 en SPI3 (SCK GPIO %d, SO GPIO %d, CS GPIO %d, 1 MHz, modo 0)",
             PIN_MAX6675_SCLK, PIN_MAX6675_MISO, PIN_MAX6675_CS);

    spi_device_interface_config_t dev_cfg = {
        .clock_speed_hz = 1000000,          // 1 MHz
        .mode           = 0,                // Modo 0 (CPOL=0, CPHA=0)
        .spics_io_num   = PIN_MAX6675_CS,   // GPIO 15
        .cs_ena_pretrans = 1,               // Dar tiempo a SO tras activar CS
        .queue_size     = 1,
        .flags          = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_NO_DUMMY,
    };

    ret = spi_bus_add_device(MAX6675_SPI_HOST, &dev_cfg, &s_max6675_dev);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Fallo al registrar MAX6675 en el bus SPI: %s", esp_err_to_name(ret));
        spi_bus_free(MAX6675_SPI_HOST);
        s_max6675_available = false;
        return ret;
    }

    s_max6675_available = true;
    ESP_LOGI(TAG, "Dispositivo SPI registrado (CS GPIO %d).", PIN_MAX6675_CS);
    return ESP_OK;
}

esp_err_t sensor_max6675_read(float *out_temp, bool *out_connected)
{
    if (!s_max6675_available || s_max6675_dev == NULL) {
        if (out_connected) *out_connected = false;
        if (out_temp) *out_temp = 0.0f;
        return ESP_ERR_INVALID_STATE;
    }

    spi_transaction_t t = {
        .rxlength = 16,
        .flags = SPI_TRANS_USE_RXDATA,
    };

    esp_err_t ret = spi_device_polling_transmit(s_max6675_dev, &t);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Error en transacción SPI del MAX6675: %s", esp_err_to_name(ret));
        if (out_connected) *out_connected = false;
        return ret;
    }

    uint16_t raw_data = ((uint16_t)t.rx_data[0] << 8) | t.rx_data[1];
    // D15 y D1 siempre son cero. D0 queda en alta impedancia y se ignora.
    bool invalid_frame = (raw_data & 0x8002) != 0;
    bool is_open = (raw_data & 0x0004) != 0;
    float temp = (float)((raw_data >> 3) & 0x0FFF) * 0.25f;

    static bool logged_frame = false;
    static TickType_t last_log;
    TickType_t now = xTaskGetTickCount();
    if (!logged_frame || now - last_log >= pdMS_TO_TICKS(10000)) {
        const char *status = invalid_frame ? "trama invalida" :
                             is_open ? "sonda abierta" : "trama valida";
        ESP_LOGI(TAG, "SPI raw=0x%04X, temp=%.2f C, %s", (unsigned)raw_data, temp, status);
        logged_frame = true;
        last_log = now;
    }

    bool connected = !invalid_frame && !is_open;
    if (out_connected) *out_connected = connected;
    if (out_temp) *out_temp = connected ? temp : 0.0f;
    return invalid_frame ? ESP_ERR_INVALID_RESPONSE : ESP_OK;
}

bool sensor_max6675_is_available(void)
{
    return s_max6675_available;
}
