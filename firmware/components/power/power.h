// Battery saving. Stock only puts Wi-Fi into modem sleep and switches itself off after
// 30 min idle; it never slows or sleeps the CPU. Here, on battery with the saver on:
//   - Wi-Fi maximum modem sleep (as stock): the radio wakes for DTIM beacons only;
//   - sensors in low-power mode (SCD40 every 30 s, PM fan sampled; sensors_set_low_power);
//   - only with settings.cpu_saver (experimental): CPU frequency scaling 240 -> 80 MHz idle
//     and automatic light sleep between tasks, blocked while the status light is lit (its PWM
//     stops in light sleep; see board_led). Off by default: the simulator cannot check it (its
//     timer model loses esp_timer alarms once the CPU clock is switched), and esp_timer drives
//     the update restart and the boot guard, so it must be proven on the real unit first.
// On USB everything runs at full rate. Re-evaluated every second (USB plug, settings).
#pragma once

#include <stdbool.h>

void power_start(void);  // after net_init (Wi-Fi power save needs the driver)

// "usb", "battery", "battery saver" or "battery saver + CPU"
const char *power_mode_name(void);
