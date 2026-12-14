idf_component_register(
    SRCS "sensor_bme280.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES config_pins esp_driver_i2c freertos
)
