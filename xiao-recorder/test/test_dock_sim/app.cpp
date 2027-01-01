#include "build.h"
#include "../../src/dock/main.cpp"
// What a reset leaves in RTC memory.
namespace sim { uint32_t& keptTries() { return ::keptTries; } }
