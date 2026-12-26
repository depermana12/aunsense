idf_component_register(SRCS "button_input.c" "app_state.c" "attendance-device.c"
                       INCLUDE_DIRS "."
                       REQUIRES board fingerprint nvs_flash esp_driver_gpio esp_app_format
                                storage timekeeper ui net)
