set pagination off
target remote 127.0.0.1:1234
# Keep the RAM-only private-access state after BLE provisioning: skip the reboot timer.
break *0x400d59a9
commands
  silent
  set $a0 = 0x4016c038
  set $pc = 0x400d59b2
  continue
end
# Neutralise arch_flash_write's "data from DROM" check: the literal it compares the source
# against (0x3fefffff) -> 0, so any source (incl. the PSRAM OTA buffer QEMU can read) is accepted.
# (literal patch does not stick: mmapped flash)
break *0x401642df if $a3 <= 0x3fefffff
commands
  silent
  set $a6 = 0
  continue
end
define seedcfg
  set {char[9]}0x3ffc6064 = "10.0.2.2"
  set {char[5]}0x3ffc605c = "1883"
  set {char[10]}0x3ffc601c = "cgdn1-sim"
  set {char[9]}0x3ffc5fdc = "qingping"
  set {char[9]}0x3ffc5f9c = "qingping"
  set {char[18]}0x3ffc5f5c = "qingping/SIM/down"
  set {char[16]}0x3ffc5f1c = "qingping/SIM/up"
end
break *0x400eb19d
commands
  silent
  set $a10 = 1
  seedcfg
  continue
end
break *0x400eb1a3
commands
  silent
  set $a10 = 1
  continue
end
break *0x400eb40d
commands
  silent
  seedcfg
  continue
end
continue
