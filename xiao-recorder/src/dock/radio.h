#pragma once

#include <stdint.h>

namespace dock {
namespace radio {

// Published by the protocol task. A stalled task cannot keep renewing this lease.
// `report` is for one fault report, also during therapy: no setup, no uploads.
void permit(bool join, bool upload, bool report);
void revoke();
bool startTask();
bool sends();       // there is a server to send to, and a task that does
bool canUpload();
bool canReport();
void toggleSetup();
bool setupAvailable();
void travelSetup(bool open, bool cancel);
bool serving();

}  // namespace radio
}  // namespace dock
