idf_component_register(
    SRCS "roaster_fsm.c"
    INCLUDE_DIRS "include" "."
    REQUIRES
        config_pins
        actuators
        sensor_hx711
        sdcard_logger
        wifi_manager
        system_events
        freertos
)
