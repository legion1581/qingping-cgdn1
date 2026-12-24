idf_component_register(SRCS "update.c" INCLUDE_DIRS "."
                       REQUIRES esp_timer
                       PRIV_REQUIRES esp_http_client esp-tls mbedtls app_update esp_app_format json settings net memwatch log)
