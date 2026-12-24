// MQTT client for Home Assistant and other consumers (esp-mqtt).
//
// Publishes the readings as one retained JSON object on <base>/state every
// settings.mqtt_interval_s and right after connecting; <base>/status is "online", with
// "offline" as the last will. With settings.mqtt_ha it also publishes Home Assistant MQTT
// discovery (homeassistant/sensor/<uid>/<key>/config, retained), so the sensors show up as one
// device without any YAML. <base> = settings.mqtt_topic, or qingping/<host name>.
#pragma once

#include <stdbool.h>

typedef struct {
  bool on;
  bool connected;
  char base[80];  // base topic in use
} mq_status_t;

// Call after net_init(); does nothing until Wi-Fi is up and MQTT is switched on.
void mq_start(void);
// Settings changed: reconnect with them (or stop).
void mq_apply(void);
void mq_status(mq_status_t *out);
