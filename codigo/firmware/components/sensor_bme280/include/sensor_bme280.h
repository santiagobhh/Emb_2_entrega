#ifndef SENSOR_BME280_H
#define SENSOR_BME280_H

#include "esp_err.h"

typedef struct {
    float temp_c;
    float pressure_hpa;
    float humidity_pct;
} bme280_sample_t;

esp_err_t sensor_bme280_init(void);
esp_err_t sensor_bme280_read(bme280_sample_t *sample);

#endif
