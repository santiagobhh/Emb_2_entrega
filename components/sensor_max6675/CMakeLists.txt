idf_component_register(
    SRCS "sensor_max6675.c"
    INCLUDE_DIRS "include" "."
    REQUIRES config_pins esp_driver_spi freertos
)
