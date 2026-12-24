// Firmware updates from GitHub releases (CONFIG_CGDN1_UPDATE_REPO, a public repository).
//
// A check reads the repository's latest release: its tag (vMAJOR.MINOR.PATCH), notes and the
// asset named cgdn1-*.bin. If the tag is newer than the running version, an update is offered.
// Installing streams that asset into the other app slot with the same checks as the web page's
// upload (an ESP32 app image for this device), then restarts into it. Nothing is installed
// without update_install(). With settings()->upd_auto the device checks once a day (the first
// time two minutes after start).
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
  bool checking;        // a check is running
  bool installing;      // a download/install is running
  bool available;       // latest is newer than the running version
  int progress;         // install progress, 0..100 (-1 when not installing)
  int64_t checked_at;   // Unix time of the last finished check (0: never)
  char latest[24];      // latest release version, without the "v" ("" until checked)
  char notes[1024];     // its release notes (trimmed)
  char error[96];       // what went wrong last ("" if nothing)
} update_status_t;

// progress_cb: the screen's update bar (pct, or -1 when an install ends without restarting).
void update_start(void (*progress_cb)(int pct));
void update_check_now(void);
// Starts installing the release found by the last check; false if there is none to install.
bool update_install(void);
void update_status(update_status_t *out);
