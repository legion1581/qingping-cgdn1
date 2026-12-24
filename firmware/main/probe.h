// Trial build (CONFIG_CGDN1_PROBE, built with `PROBE=real|sim tools/dev.sh fw`): the full
// firmware, run once on a real unit with a guaranteed way back to the firmware that installed
// it. See probe.c.
#pragma once

// First thing in app_main: point the next boot at the other slot (stock), capture the log,
// start the log sender and the hardware watchdog.
void probe_begin(void);
// Start of a start-up step: logs the end of the previous one (with its time and free internal
// heap) and the start of this one, and feeds the watchdog.
void probe_step(const char *name);
// Wait (up to timeout_s) until the log stream to the PC is connected.
void probe_wait_stream(int timeout_s);
// Start PSRAM now (the trial build skips it at boot): chip, memory test, heap.
void probe_psram(void);
// All start-up steps done, the UI is next: status reports, UI liveness watchdog, end of trial.
void probe_init_done(void);
