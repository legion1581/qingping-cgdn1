idf_component_register(SRCS "ui.c" INCLUDE_DIRS "."
                       REQUIRES board oled gfx stockui saver levels sensors settings touch net hk weather btproxy
                                esp_timer esp_app_format)
