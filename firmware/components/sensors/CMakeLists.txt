idf_component_register(SRCS "sensors.c" "tcomp.c" INCLUDE_DIRS "."
                       REQUIRES esp_driver_i2c esp_driver_gpio esp_timer board settings levels memwatch
                       PRIV_REQUIRES nvs_flash spi_flash)
