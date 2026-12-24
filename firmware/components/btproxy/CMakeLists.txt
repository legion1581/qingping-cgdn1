set(srcs "btproxy.c")
if(CONFIG_CGDN1_BT_PVHCI)
  list(APPEND srcs "pvhci_sim.c")
endif()
idf_component_register(SRCS ${srcs} INCLUDE_DIRS "."
                       REQUIRES bt lwip esp_timer esp_app_format espressif__mdns settings sensors net memwatch
                       WHOLE_ARCHIVE)
if(CONFIG_CGDN1_BT_PVHCI)
  foreach(f esp_bt_controller_init esp_bt_controller_deinit esp_bt_controller_enable
            esp_bt_controller_disable esp_bt_controller_get_status
            esp_vhci_host_check_send_available esp_vhci_host_send_packet
            esp_vhci_host_register_callback)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${f}")
  endforeach()
endif()
