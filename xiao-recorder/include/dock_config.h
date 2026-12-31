#pragma once

// Separate from the paired Bluetooth recorder. No credentials in a stock build.
#if __has_include("dock_secrets.h")
#include "dock_secrets.h"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID ""
#define WIFI_PASSWORD ""
#endif
#ifndef SETUP_PASSWORD
#define SETUP_PASSWORD ""
#endif
#ifndef HOSTNAME
#define HOSTNAME "as11-dock"
#endif
#ifndef SLEEP_URL
#define SLEEP_URL ""
#define SLEEP_TOKEN ""
#endif
