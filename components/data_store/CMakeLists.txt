idf_component_register(
    SRCS "data_store.c"
    INCLUDE_DIRS "include"
    REQUIRES
        sdcard_logger
        time_service
        system_events
        config_pins
        nvs_flash
        fatfs
        vfs
        esp_timer
        freertos
)

