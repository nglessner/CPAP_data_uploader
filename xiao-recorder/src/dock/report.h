// Sends one status record about a fault, from memory: the card may be the
// trouble. The server gets it as a small card file of its own.
#pragma once

#include <stdint.h>
#include <string>

namespace dock {
namespace report {

// Loop task. False while the record before this one is on its way.
bool offer(const char* boot, unsigned number, const std::string& stat);
bool taken();   // the server has it, said once
// Upload task, which has the stack for TLS. Returns at once with nothing to do.
void send();

}  // namespace report
}  // namespace dock
