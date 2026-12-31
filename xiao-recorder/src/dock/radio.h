#pragma once

#include <stdint.h>

namespace dock {
namespace radio {

// Published by the protocol task. A stalled task cannot keep renewing this lease.
void permit(bool join, bool upload);
void revoke();
bool startTask();
bool canUpload();
void toggleSetup();
bool setupAvailable();
void travelSetup(bool open, bool cancel);
bool serving();

}  // namespace radio
}  // namespace dock
