idf_component_register(SRCS "update.c" "fwota.c" INCLUDE_DIRS "."
                       REQUIRES esp_timer esp_partition app_update esp_app_format
                       PRIV_REQUIRES gfx esp_http_client esp-tls mbedtls app_update esp_app_format json settings net memwatch log)
