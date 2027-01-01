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

// The 24 V reading on IO4, 1/101 of the voltage after R1. It has two tests:
// this board's measured floor, and the fall since boot, which leaves out the
// divider's 1 % parts and the ADC's offset. In ADC millivolts, 10 is about 1 V.
class Supply {
  public:
    // The board's own Wi-Fi current, 0.12 A through R1's 4.7 ohm, is 0.56 V
    // or 5.6 mV here. The rest is sag of the supply. Provisional.
    static constexpr uint32_t ALLOWED = 6 + 10, HIGHEST = 270;

    explicit Supply(uint32_t floorMv) : floor_(floorMv) {}

    // Median of three: one bad ADC reading decides nothing.
    bool add(uint32_t mv) {
        last_[count_++ % 3] = mv;
        if (count_ < 3) return false;
        uint32_t a = last_[0], b = last_[1], c = last_[2];
        level_ = a > b ? (b > c ? b : a > c ? c : a) : (a > c ? a : b > c ? c : b);
        if (!baseline_) settle();
        return ok();
    }
    bool ready() const { return baseline_; }
    // The upper limit is absolute: a baseline taken under load is only low.
    bool ok() const {
        return baseline_ && level_ + ALLOWED >= baseline_ && level_ >= floor_ && level_ <= HIGHEST;
    }
    uint32_t level() const { return level_; }
    uint32_t baseline() const { return baseline_; }

  private:
    // Eight plausible levels in a row within 4 mV, with the radio still off.
    void settle() {
        if (!steady_ || level_ < low_) low_ = level_;
        if (!steady_ || level_ > high_) high_ = level_;
        if (level_ < floor_ || level_ > HIGHEST || high_ - low_ > 4) { steady_ = sum_ = 0; return; }
        sum_ += level_;
        if (++steady_ == 8) baseline_ = (sum_ + 4) / 8;
    }
    const uint32_t floor_;
    uint32_t last_[3] = {}, count_ = 0, level_ = 0, baseline_ = 0;
    uint32_t steady_ = 0, sum_ = 0, low_ = 0, high_ = 0;
};

class RadioPolicy {
  public:
    // Provisional bench thresholds in raw channel units.
    static constexpr int8_t TX_QUARTER_DBM = 28;
    static constexpr uint32_t JOIN_MS = 60000, PUSH_MS = 900000;
    void state(State state, uint32_t now);
    void power(JsonObjectConst params, uint32_t now);
    void uncertain() { idle_ = safe_ = qualified_ = false; }
    void voltage(bool ok, uint32_t now);
    bool allow(uint32_t now) const { return fresh(now) && now - since_ >= JOIN_MS; }
    bool upload(uint32_t now) const { return fresh(now) && now - since_ >= PUSH_MS; }

  private:
    bool fresh(uint32_t now) const;
    bool idle_ = false, safe_ = false, qualified_ = false;
    uint32_t stateAt_ = 0, powerAt_ = 0, voltageAt_ = 0, since_ = 0;
};

// Which part is in trouble, for a reader who doesn't know the gate reasons.
const char* faultType(const char* gate);

// When a fault may be sent at once, also while the AirSense runs or when its
// state is unknown. One short record a try. Everything else waits for RadioPolicy.
class FaultReport {
  public:
    enum Kind : uint8_t { Stop, Card, Supply, KINDS };  // the most urgent first
    // The blower and heater draw most just after a start.
    static constexpr uint32_t QUIET_MS = 300000;
    static constexpr uint32_t STEADY_MS = 60000;   // of good supply before a try
    static constexpr uint32_t TRY_MS = 30000, AGAIN_MS = 900000;
    static constexpr uint32_t LASTING_MS = 60000;  // shorter trouble is not reported
    static constexpr uint32_t REPEAT_MS = 43200000;
    static constexpr unsigned TRIES = 3;

    // `kept` survives a reset. It counts the tries after a stop and any try
    // that a reset cut short, so a dock that Wi-Fi resets gives up. Any other
    // value than a small one also means no tries.
    explicit FaultReport(uint32_t& kept) : kept_(kept) {}

    void therapyStarted(uint32_t now) { quiet_ = true; quietAt_ = now; end(); }
    // True once the trouble has lasted and is new: put it into words now.
    bool lasting(Kind kind, bool present, uint32_t now);
    void stopped();  // nothing else matters any more
    // Call every pass. True while Wi-Fi may be on for a report.
    bool update(bool supplyOk, bool undisturbed, uint32_t now);
    void sent() { if (trying_) items_[current_].due = false; end(); }

    bool trying() const { return trying_; }
    Kind current() const { return current_; }
    bool due(Kind kind) const { return items_[kind].due; }
    bool gaveUp() const;

  private:
    struct Item { bool present, due, told; unsigned tries; uint32_t since, toldAt; };
    bool left(Kind kind) const { return (kind == Stop ? kept_ : items_[kind].tries) < TRIES; }
    void begin(Kind kind, uint32_t now);
    void end();
    uint32_t& kept_;
    Item items_[KINDS] = {};
    Kind current_ = Stop;
    bool trying_ = false, quiet_ = true, resting_ = false, steady_ = false;
    uint32_t quietAt_ = 0, triedAt_ = 0, steadyAt_ = 0;
};

// Blinks slow enough to count, then a pause. Zero means no trouble.
inline bool blinking(unsigned code, uint32_t elapsed) {
    if (!code) return elapsed % 1500 < 50;
    uint32_t at = elapsed % (code * 600 + 1400);
    return at < code * 600 && at % 600 < 300;
}

}  // namespace dock
