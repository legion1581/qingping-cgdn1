idf_component_register(SRCS "board.c" INCLUDE_DIRS "."
                       REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_gptimer esp_adc spi_flash esp_rom esp_pm)
