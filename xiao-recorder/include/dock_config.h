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
// Lowest IO4 reading, in ADC millivolts, at which this board may use Wi-Fi.
// Measure it on the board, with Wi-Fi on: its own 0.12 A in R1 costs 5.6 mV.
// The default is only a guess that a 12 V supply cannot pass.
#ifndef SUPPLY_FLOOR_MV
#define SUPPLY_FLOOR_MV 210
#endif
#ifndef SLEEP_URL
#define SLEEP_URL ""
#define SLEEP_TOKEN ""
#endif
