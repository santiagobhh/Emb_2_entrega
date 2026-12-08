idf_component_register(
    SRCS "mqtt_manager.c"
    INCLUDE_DIRS "include" "."
    REQUIRES
        mqtt
        roaster_fsm
        system_events
        wifi_manager
        data_store
        time_service
        esp_timer
        freertos
        log
)
