idf_component_register(SRCS "net.c" "roster.c" "sync.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_wifi esp_netif esp_event nvs_flash console
                                     esp_driver_uart esp_timer esp_http_client mbedtls
                                     esp_app_format espressif__cjson storage timekeeper ui fingerprint
                                     freertos esp_system)
