SECTIONS
{
  .t_check  0x401C26D8 : { *(.t_check) }
  .t_send   0x401C26E4 : { *(.t_send) }
  .t_reg    0x401C2708 : { *(.t_reg) }
  .t_init   0x401C27BC : { *(.t_init) }
  .blob     0x401C27D0 : { *(.blob) }
  .t_enable 0x401C298C : { *(.t_enable) }
  .t_status 0x401C2B34 : { *(.t_status) }
  /DISCARD/ : { *(*) }
}
ASSERT(ADDR(.blob) + SIZEOF(.blob) <= 0x401C2924, "shim does not fit in esp_bt_controller_init")
