// The Bluetooth side: finds the machine, opens its encrypted session, waits
// for therapy and records the stream. It only reads; it never writes a setting.
#pragma once

#include <Arduino.h>

namespace machine {

struct Status {
    bool connected, therapy, streaming, paused;
    bool quiet;                      // connected, and therapy off long enough to be lent
    int rssi;
    uint32_t blocks, events;         // since boot
    uint32_t sessions;
    uint32_t rxDropped;              // bytes of notifications lost to a full buffer
    uint32_t badFrames;              // frames that did not decrypt or parse
    uint64_t lastBlockEndMs;         // machine time
    uint32_t lastStreamAgoMs;        // since the last block, UINT32_MAX if none
    char note[96];                   // why it is not recording
};

void begin();
void pause(bool on);                 // remembered across restarts
void rest(uint32_t ms);              // let go of the machine this long, but never while recording
// For Wi-Fi, which hardly works beside the connection: lets go of the machine for
// at most this long, if it is quiet and says once more that therapy is off.
bool lend(uint32_t ms);
void takeBack();
Status status();

}  // namespace machine
