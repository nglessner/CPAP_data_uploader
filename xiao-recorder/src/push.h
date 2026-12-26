// Sends the card's files to a Sleep server whenever it can: on Wi-Fi, with the
// time known, and never while therapy runs.
#pragma once

#include <cstdint>

namespace push {

struct Status {
    const char* note;        // what the last round came to
    int http;                // the last answer, 0 if there was none
    uint32_t sent;           // bytes since boot
    uint32_t okAt;           // millis() of the last complete round, 0 if none
};

void begin();
Status status();

}  // namespace push
