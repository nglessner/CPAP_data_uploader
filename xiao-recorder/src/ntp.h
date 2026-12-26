// NTP time, kept by the chip's own clock while Wi-Fi is off.
#pragma once

#include <stdint.h>

namespace ntp {

void begin();
bool synced();
uint64_t utcMs();

}  // namespace ntp
