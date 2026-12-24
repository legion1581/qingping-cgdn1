# Seed stock 4.8.5's private-MQTT ("airmx") config at runtime so it connects to a local broker,
# for the simulator only. Run against QEMU's gdb stub (CGDN1_QEMU_ARGS="-gdb tcp:127.0.0.1:1234")
# while tools/sim_mqtt_ota.py is serving, on a unit that is already on Wi-Fi:
#
#   xtensa-esp32-elf-gdb -batch -x tools/sim_airmx_seed.gdb
#
# Why: BLE Private-Access provisioning (tools/sim_ble_provision.py) does reach stock and the
# Wi-Fi part persists, but stock reboots right after ("绑定重启回调") and the MQTT broker config is
# held only in RAM, so after that reboot the airmx client boots with an empty config and never
# connects. Its config loader (0x400eb108) returns 0 and the task (caller 0x400eb19a) skips the
# client build at `beqz a10` (0x400eb19d, 0x400eb1a3). This forces both gates and writes the config
# buffers the client reads, so it builds the MQTT client against our broker.
#
# Buffers (from the airmx config log block): ServerIp 0x3ffc6064, ServerPort 0x3ffc605c,
# ClientId 0x3ffc601c, Username 0x3ffc5fdc, Password 0x3ffc5f9c, RxTopic 0x3ffc5f5c (subscribed,
# "down"), TxTopic 0x3ffc5f1c (published, "up"). Stock 4.8.5 (ELF 02be8387f29662be) only.
set pagination off
target remote 127.0.0.1:1234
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
