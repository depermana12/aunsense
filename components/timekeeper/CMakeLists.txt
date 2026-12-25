idf_component_register(SRCS "timekeeper.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_driver_i2c board)