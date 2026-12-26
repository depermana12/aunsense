idf_component_register(SRCS "storage.c" "attendance_rules.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES joltwallet__littlefs freertos esp_system)
