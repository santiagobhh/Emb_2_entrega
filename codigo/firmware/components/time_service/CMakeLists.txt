idf_component_register(
    SRCS "time_service.c"
    INCLUDE_DIRS "include" "."
    REQUIRES
        rtc_ds3231
        system_events
        mqtt_manager
        esp_netif
        lwip
        esp_timer
        freertos
)

