#pragma once

#include "dock_can.h"

namespace dock {

// One instance per boot, owned by the RX task. A quiet bus is acceptable
// only on a fixture independently verified at the configured rate.
class Qualification {
  public:
    enum class Result { Observe, Normal, Fault };

    void start(uint32_t now, int16_t edges, bool low) {
        if (started_) return;
        started_ = true;
        since_ = now;
        edges_ = edges;
        activity_ = low;
    }

    Result observe(uint32_t now, int16_t edges, bool low, bool healthy,
                   const Frame* frame, bool knownFixture) {
        if (!started_ || result_ != Result::Observe) return result_;
        if (!healthy) return result_ = Result::Fault;
        if (edges != edges_ || low) activity_ = true;
        if (frame) {
            activity_ = true;
            if (frame->extended || frame->remote || !frame->dlc || frame->dlc > 8 ||
                (frame->id != 0x2c8 && frame->id != 0x796))
                return result_ = Result::Fault;
            boot_ = frame->id == 0x2c8;
            return result_ = Result::Normal;
        }
        if (now - since_ < 3000) return Result::Observe;
        if (activity_ || !knownFixture) return result_ = Result::Fault;
        quiet_ = true;
        return result_ = Result::Normal;
    }

    bool silent() const { return started_ && !activity_ && result_ != Result::Fault; }

    // Normal TWAI must acknowledge a repeated startup frame before the
    // peer can progress. Wait only in that case, never on a quiet late boot.
    bool discoveryReady(uint32_t elapsedMs, bool sawBoot) const {
        return result_ == Result::Normal && (boot_ || quiet_ || sawBoot || elapsedMs >= 15000);
    }

  private:
    Result result_ = Result::Observe;
    bool started_ = false, activity_ = false, boot_ = false, quiet_ = false;
    int16_t edges_ = 0;
    uint32_t since_ = 0;
};

}  // namespace dock
