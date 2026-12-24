// Config web page on port 80: live readings, settings, Wi-Fi, HomeKit, firmware update.
//
//   GET  /                 the page (components/web/www/index.html)
//   GET  /api/state        readings, levels, battery, network, HomeKit, firmware
//   GET  /api/config       settings (passwords never returned)
//   POST /api/config       JSON with any subset of the settings fields
//   GET  /api/scan         Wi-Fi networks
//   POST /api/ota          raw application image (.bin); written to the other OTA slot,
//                          made the boot slot, then the device restarts
//   POST /api/homekit/code {"code":"123-45-678"} (factory setup info: check + keep the label code)
//   POST /api/reboot, /api/homekit/reset, /api/co2/calibrate?ppm=420, /api/saver (start the
//        screensaver now, to try a style)
//
// With an admin password set, everything except GET / and GET /api/state needs HTTP basic
// auth (user "admin"). In setup mode unknown URLs redirect to the page (captive portal).
#pragma once

// ota_progress_cb (may be NULL) gets the update progress 0..100 once the upload is a valid
// image, and -1 if it then fails; called from the HTTP server task.
// saver_cb (may be NULL) starts the screensaver now (POST /api/saver).
void web_start(void (*ota_progress_cb)(int pct), void (*saver_cb)(void));
