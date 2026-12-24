idf_component_register(SRCS "mq.c" INCLUDE_DIRS "."
                       REQUIRES mqtt json esp_wifi esp_app_format esp_timer settings sensors net memwatch)
