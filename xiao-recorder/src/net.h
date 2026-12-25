// Wi-Fi, NTP, the HTTP API and over-the-air updates. Wi-Fi is off while a
// night is being recorded, so the radio belongs to Bluetooth.
#pragma once

namespace net {

void begin();
void loop();

}  // namespace net
