idf_component_register(
    SRCS "main.c" "telemetry_v2.c"
    INCLUDE_DIRS "."
    REQUIRES
        config_pins
        actuators
        i2c_bus_manager
        spi_bus_manager
        sensor_max6675
        sensor_bme280
        rtc_ds3231
        sdcard_logger
        oled_display
        button_controller
        roaster_fsm
        serial_telemetry
        wifi_manager
        system_events
        mqtt_manager
        time_service
        data_store
        nvs_flash
        esp_timer
)
