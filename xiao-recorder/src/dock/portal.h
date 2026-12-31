#pragma once

#include "dock_setup.h"

namespace dock {
namespace portal {

bool load(Networks& out);
bool start();
bool finished();
void stop();

}  // namespace portal
}  // namespace dock
