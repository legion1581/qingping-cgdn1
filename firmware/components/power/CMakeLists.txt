idf_component_register(SRCS "power.c" INCLUDE_DIRS "."
                       REQUIRES esp_pm esp_wifi esp_timer board settings sensors)
