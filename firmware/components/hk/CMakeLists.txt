idf_component_register(SRCS "hk.c" "mfi.c" INCLUDE_DIRS "."
                       REQUIRES esp_hap_core esp_hap_apple_profiles mu_srp mbedtls esp_event esp_app_format
                                nvs_flash esp_partition esp_hw_support esp_timer esp_driver_i2c board sensors
                                settings levels memwatch
                       PRIV_REQUIRES libsodium esp_hap_platform esp_http_server espressif__mdns)
# mfi.c answers the SDK's pair setup M4 hook: it needs the SDK's private headers.
idf_component_get_property(hap_core_dir esp_hap_core COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${hap_core_dir}/src/priv_includes")
