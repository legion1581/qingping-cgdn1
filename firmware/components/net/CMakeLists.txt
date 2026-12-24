idf_component_register(SRCS "net.c" INCLUDE_DIRS "."
                       REQUIRES esp_wifi esp_netif esp_event lwip esp_timer settings espressif__mdns memwatch)
