// SPDX-License-Identifier: GPL-3.0-or-later
// Your network's settings, for Home Assistant and updates over Wi-Fi. Copy this file to secrets.h (git-ignored) and
// fill it in. Without secrets.h, or with WIFI_SSID "", the receiver runs on its own; with MQTT_BROKER "", it is on
// Wi-Fi for updates only.
#define WIFI_SSID "your-wifi"
#define WIFI_PASSWORD "your-wifi-password"
#define MQTT_BROKER "mqtt://192.168.0.10:1883"  // your MQTT broker, e.g. Home Assistant's Mosquitto add-on
#define MQTT_USER "bt-receiver"
#define MQTT_PASSWORD "your-mqtt-password"
// Optional: the password for updates over Wi-Fi. Left out, it is MQTT_PASSWORD; with neither, updates over Wi-Fi are
// refused.
// #define UPDATE_PASSWORD "your-update-password"
