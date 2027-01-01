// Invented, and found before include/dock_config.h, so that a test never sees
// the credentials of a real build.
#pragma once
#define SIM_CONFIG
#define WIFI_SSID "built-in"
#define WIFI_PASSWORD "built-in-pass"
#define SETUP_PASSWORD "setup-pass"
#define HOSTNAME "sim-dock"
#define SUPPLY_FLOOR_MV 210
#define SLEEP_URL "https://sleep.example"
#define SLEEP_TOKEN "sim-token"
