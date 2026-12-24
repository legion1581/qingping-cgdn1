idf_component_register(SRCS "main.c" "probe.c" INCLUDE_DIRS "."
                       REQUIRES memwatch board settings sensors touch ui net web hk power app_update esp_timer
                                esp_psram lwip logbuf mq hist weather btproxy update)
