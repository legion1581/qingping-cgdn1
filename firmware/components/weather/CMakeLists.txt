idf_component_register(SRCS "weather.c" INCLUDE_DIRS "."
                       REQUIRES settings memwatch
                       PRIV_REQUIRES esp_http_client json net stockui)
