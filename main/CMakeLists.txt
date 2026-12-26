idf_component_register(SRCS "attendance-device.c"
                       INCLUDE_DIRS "."
                       REQUIRES board fingerprint nvs_flash esp_driver_gpio storage timekeeper ui net)