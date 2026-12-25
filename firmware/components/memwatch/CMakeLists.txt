# WHOLE_ARCHIVE: the heap hooks override weak symbols in the heap component, and the
# --wrap targets in psram_tasks.c must link whatever references them.
set(priv spi_flash esp_hw_support log esp_partition esp_system esp_http_server esp_wifi wpa_supplicant app_update bt)
idf_component_register(SRCS "memwatch.c" "psram_tasks.c" INCLUDE_DIRS "."
                       LDFRAGMENTS "extram.lf"
                       REQUIRES freertos heap esp_timer
                       PRIV_REQUIRES ${priv}
                       WHOLE_ARCHIVE)
# Calls a PSRAM-stack task must not make itself: forwarded to an internal-stack worker
# (psram_tasks.c). Keep this list in step with the FWD lines there.
set(wraps esp_partition_read esp_partition_read_raw esp_partition_write esp_partition_write_raw
          esp_partition_erase_range esp_partition_mmap
          esp_ota_begin esp_ota_write esp_ota_end esp_ota_abort esp_ota_set_boot_partition
          esp_ota_get_partition_description
          esp_wifi_init esp_wifi_start esp_wifi_stop esp_wifi_restore esp_wifi_connect esp_wifi_disconnect
          esp_wifi_clear_ap_list esp_wifi_set_mode esp_wifi_get_mode esp_wifi_set_config esp_wifi_get_config
          esp_wifi_get_mac esp_wifi_set_storage esp_wifi_set_ps esp_wifi_scan_start esp_wifi_scan_stop
          esp_wifi_scan_get_ap_num esp_wifi_scan_get_ap_records esp_wifi_sta_get_ap_info
          esp_wifi_wps_enable esp_wifi_wps_start esp_wifi_wps_disable
          esp_restart xTaskCreatePinnedToCore httpd_start)
if(CONFIG_BT_ENABLED AND NOT CONFIG_CGDN1_BT_PVHCI)
  list(APPEND wraps esp_vhci_host_check_send_available esp_vhci_host_send_packet)
endif()
foreach(sym ${wraps})
  target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${sym}")
endforeach()
