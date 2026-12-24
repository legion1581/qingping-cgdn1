idf_component_register(SRCS "hist.c" INCLUDE_DIRS "."
                       REQUIRES sensors
                       PRIV_REQUIRES esp_partition esp_rom freertos memwatch)
