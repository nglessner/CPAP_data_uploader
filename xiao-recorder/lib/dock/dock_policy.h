#pragma once

#include <ArduinoJson.h>
#include <stdint.h>

namespace dock {

enum class State { Unknown, Standby, Therapy };

// The chip can report power-on for several whole-chip resets. This is only
// permission to qualify again, never permission to drive the bus.
class RestartPolicy {
  public:
    explicit RestartPolicy(bool wholeChip) : eligible_(wholeChip) {}
    bool canQualify() const { return eligible_; }
    void trip() { eligible_ = false; }
  private:
    bool eligible_;
};

// A low sample alone may just be a bit in a healthy frame. The S3 pulse
// counter sees the intervening recessive edges without an interrupt per bit.
class DominantMonitor {
  public:
    bool stuck(bool low, int16_t edges, uint64_t nowUs) {
        if (!low || !low_ || edges != edges_) sinceUs_ = nowUs;
        edges_ = edges;
        low_ = low;
        return low && nowUs - sinceUs_ >= 1000;
    }
  private:
    bool low_ = false;
    int16_t edges_ = 0;
    uint64_t sinceUs_ = 0;
};

enum class Press { None, Setup, Hold };

class Button {
  public:
    // Arm only after a stable release, including after a stop or boot.
    Press update(bool down, uint32_t now) {
        if (raw_ != down) { raw_ = down; changed_ = now; }
        if (!ready_) {
            if (!down && now - changed_ >= 50) ready_ = true;
            return Press::None;
        }
        if (!pressed_ && down && now - changed_ >= 50) {
            pressed_ = true;
            start_ = changed_;
        }
        if (!pressed_) return Press::None;
        if ((down ? now : changed_) - start_ >= 2000) {
            ready_ = pressed_ = false;
            return Press::Hold;
        }
        if (!down && now - changed_ >= 50) {
            pressed_ = false;
            return Press::Setup;
        }
        return Press::None;
    }
  private:
    uint32_t changed_ = 0, start_ = 0;
    bool raw_ = true, ready_ = false, pressed_ = false;
};

// Only a deliberate hold can request an AP after CAN has been latched
// off. Neither condition below establishes that the lead is unplugged.
enum class BusExit { Fault, Silent, FirstProbeFailed };

class TravelSetup {
  public:
    void stopped(BusExit result, bool held, bool sendFailed) {
        eligible_ = (held && result == BusExit::Silent) ||
                    (sendFailed && result == BusExit::FirstProbeFailed);
        pending_ = eligible_ && held;
    }

    bool eligible() const { return eligible_; }
    bool request(Press press, bool healthy) {
        if (!healthy) eligible_ = false;
        bool open = eligible_ && (pending_ || press == Press::Hold);
        pending_ = false;
        return open;
    }
  private:
    bool eligible_ = false, pending_ = false;
};

class RadioPolicy {
  public:
    // Provisional bench thresholds in raw channel units and ADC millivolts.
    static constexpr int8_t TX_QUARTER_DBM = 28;
    static constexpr uint32_t JOIN_MS = 60000, PUSH_MS = 900000;
    void state(State state, uint32_t now);
    void power(JsonObjectConst params, uint32_t now);
    void uncertain() { idle_ = safe_ = qualified_ = false; }
    static bool voltageOk(uint32_t mv) { return mv >= 230 && mv <= 260; }
    void voltage(uint32_t mv, uint32_t now);
    bool allow(uint32_t now) const { return fresh(now) && now - since_ >= JOIN_MS; }
    bool upload(uint32_t now) const { return fresh(now) && now - since_ >= PUSH_MS; }

  private:
    bool fresh(uint32_t now) const;
    bool idle_ = false, safe_ = false, qualified_ = false;
    uint32_t stateAt_ = 0, powerAt_ = 0, voltageAt_ = 0, since_ = 0;
};

}  // namespace dock
