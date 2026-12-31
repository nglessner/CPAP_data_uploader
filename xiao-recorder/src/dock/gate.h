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
    static void trip();
    static bool armed();
    static bool request(Read op, uint32_t id);

#if defined(DOCK_LISTEN_ONLY) || defined(DOCK_DUMMY_BUS)
    bool listen();
    bool poll(Drain& drain, uint32_t& damage);
    BusExit stop();
  private:
    bool install(bool normal);
    bool installed_ = false, normal_ = false, running_ = false, received_ = false;
    uint32_t normalAt_ = 0, checked_ = 0;
    Qualification qualification_;
#endif
};

}  // namespace dock
