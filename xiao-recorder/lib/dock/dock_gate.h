#pragma once

#include "dock_can.h"

namespace dock {

// When a listening dock may take part in the bus. One instance per boot,
// owned by the RX task.
//
// Listening cannot disturb anything, so nothing heard here is a fault. While
// nobody acknowledges it, a starting AirSense sends error flags and repeats
// itself. Errors, stray edges and unknown frames only start the wait again.
class Qualification {
  public:
    // Longer than the AirSense is expected to take from power to its first
    // frame. Asking a machine that is still starting would go unacknowledged
    // and end the night. To be measured, see the spec.
    static constexpr uint32_t QUIET_MS = 60000;

    void start(uint32_t now, int16_t edges, bool low) {
        if (started_) return;
        started_ = true;
        since_ = now;
        edges_ = edges;
        activity_ = low;
    }

    // True once the bus is proven: by a valid frame of the AirSense at this
    // bit rate, or by a full quiet window, normal long after its start.
    bool observe(uint32_t now, int16_t edges, bool low, bool errors, const Frame* frame) {
        if (!started_ || proven_) return proven_;
        if (frame && !frame->extended && !frame->remote && frame->dlc && frame->dlc <= 8 &&
            (frame->id == 0x2c8 || frame->id == 0x796 || frame->id == RESPONSE_ID)) {
            activity_ = true;
            // 0x382 is a stream or reply left over from before a restart.
            ready_ = frame->id != 0x796;
            return proven_ = true;
        }
        if (edges != edges_ || low || errors || frame) {
            activity_ = true;
            edges_ = edges;
            since_ = now;
        }
        if (now - since_ < QUIET_MS) return false;
        ready_ = true;
        return proven_ = true;
    }

    // Nothing at all heard since boot.
    bool silent() const { return started_ && !activity_; }

    // After only the start-up log, acknowledge it first: the AirSense can't
    // get to its start notice before.
    bool discoveryReady(uint32_t elapsedMs, bool sawBoot) const {
        return proven_ && (ready_ || sawBoot || elapsedMs >= 15000);
    }

  private:
    bool started_ = false, activity_ = false, proven_ = false, ready_ = false;
    int16_t edges_ = 0;
    uint32_t since_ = 0;
};

}  // namespace dock
