idf_component_register(SRCS "ui.c"
                       "fonts/fingerprint_assets.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES lvgl__lvgl espressif__esp_lvgl_port timekeeper)
