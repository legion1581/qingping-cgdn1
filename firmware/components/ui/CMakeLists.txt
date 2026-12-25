idf_component_register(SRCS "ui.c" "menu.c" "games.c" "ball.c" "road.c" "wifiui.c" INCLUDE_DIRS "."
                       REQUIRES board oled gfx stockui saver levels sensors settings touch net hk weather btproxy tiles qrcode
                                esp_timer esp_app_format)
