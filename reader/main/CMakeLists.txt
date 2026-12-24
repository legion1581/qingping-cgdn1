idf_component_register(SRCS "reader_main.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_wifi esp_event esp_netif spi_flash esp_hw_support driver nvs_flash lwip app_update esp_timer)
