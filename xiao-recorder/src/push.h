// Sends the card's files to a Sleep server whenever it can: on Wi-Fi, with the
// time known, and once therapy has been off for a while. Lets go of the machine
// meanwhile, because the two share a radio.
#pragma once

#include <cstdint>

namespace push {

struct Status {
    const char* note;        // what the last round came to
    int http;                // the last answer, 0 if there was none
    uint32_t sent;           // bytes since boot
    uint32_t okAt;           // millis() of the last complete round, 0 if none
    bool failed;             // the last round could not send
};

bool begin();    // false when it can't send
Status status();

}  // namespace push
