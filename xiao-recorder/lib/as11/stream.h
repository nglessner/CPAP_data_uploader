// Turns the AirSense 11's StreamData reports into one-second CDS1 blocks.
// Ported from hms-cpap's As11Stream by way of cpap-relay (both MIT, see
// ../../NOTICE); the output must stay byte-identical to cpap-relay's.
#pragma once

#include <ArduinoJson.h>
#include <functional>
#include <string>
#include "frame.h"

namespace as11 {

constexpr int INTERVAL_MS = 40;
constexpr int16_t NO_VALUE = INT16_MIN;

// "2026-10-17T14:02:33.656Z" to UTC ms; 0 when it does not parse.
uint64_t isoToMs(const char* s);

int16_t quantise(int channel, JsonVariantConst value);

class SecondAssembler {
  public:
    // Called with the encoded block and the machine time at which it ends. A
    // full block ends with the report being handled; any other ended with an
    // earlier one.
    using Sink = std::function<void(const Bytes& block, uint64_t endMs, bool full)>;

    explicit SecondAssembler(Sink sink) : sink_(std::move(sink)) { reset(); }
    void setSerial(const std::string& serial) { serial_ = serial; }
    void onStreamData(JsonObjectConst params);
    void flush();

  private:
    static constexpr int FAST = 25;
    static constexpr int CHANNELS = 15;
    void reset();

    Sink sink_;
    std::string serial_;
    uint64_t startMs_;
    int intervalMs_;
    int count_;
    int16_t flow_[FAST], press_[FAST];
    int16_t slow_[CHANNELS];
    bool hasSlow_[CHANNELS];
};

}  // namespace as11
