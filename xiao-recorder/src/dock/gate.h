#pragma once

#include "dock_gate.h"
#include "dock_policy.h"

#if defined(DOCK_LISTEN_ONLY) && defined(DOCK_DUMMY_BUS)
#error Conflicting dock CAN modes
#endif

namespace dock {

// TCAN3413 standby and permission to transmit are separate states.
// Only the RX task installs, switches and stops the TWAI controller.
class GateDriver {
  public:
    static void standby();
    // Latches until a power-on reset. The first reason is kept for the card.
    static void trip(const char* why);
    static const char* reason();
    static bool armed();
    static bool asleep();       // stopped for good, with U3 in standby
    static uint32_t backlog();  // frames the driver holds, as of the last check
    static bool request(Read op, uint32_t id);

#if defined(DOCK_LISTEN_ONLY) || defined(DOCK_DUMMY_BUS)
    bool listen();
    bool poll(Drain& drain, uint32_t& damage);
    BusExit stop();
  private:
    bool install(bool normal);
    bool fault(const char* why);
    bool installed_ = false, normal_ = false, running_ = false, received_ = false;
    DominantMonitor monitor_;
    uint32_t normalAt_ = 0, checked_ = 0, errors_ = 0;
    Qualification qualification_;
#endif
};

}  // namespace dock
