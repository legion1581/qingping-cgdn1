idf_component_register(SRCS "ui.c" "menu.c" "games.c" "ball.c" INCLUDE_DIRS "."
                       REQUIRES board oled gfx stockui saver levels sensors settings touch net hk weather btproxy tiles
                                esp_timer esp_app_format)
