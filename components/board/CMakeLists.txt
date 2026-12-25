idf_component_register(SRCS "board.c"
                       INCLUDE_DIRS "include"
                       REQUIRES lvgl__lvgl espressif__esp_lvgl_port esp_lcd esp_driver_spi esp_driver_gpio)