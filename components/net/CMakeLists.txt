idf_component_register(SRCS "net.c" "roster.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_wifi esp_netif esp_event nvs_flash console
                                     esp_driver_uart esp_timer storage timekeeper ui fingerprint
                                     freertos esp_system)
