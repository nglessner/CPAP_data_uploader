// Used by `pio run -e fake`: your Wi-Fi, paired with host/fake_as11.py.
#pragma once
#include "secrets.h"
#undef AS11_CLIENT_ID
#undef AS11_MASTER_KEY
#undef AS11_ADDRESS
#undef SLEEP_URL    // replays are not nights
#define AS11_CLIENT_ID "FAKECLIENT01"
#define AS11_MASTER_KEY "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
#define AS11_ADDRESS ""
