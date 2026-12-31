#include "dock_policy.h"

namespace dock {
namespace {

// A complete, coherent report is required. Never merge fields from two
// different seconds or treat a missing reading as zero.
bool cool(JsonObjectConst p) {
    if (p["intervalMs"] != 1000) return false;
    const char* keys[] = {"HumidifierPlateCurrent", "HeatedTubeCurrent", "MotorCurrent",
                          "_APC", "_ATC", "_PCS", "_TCS", "HumidifierPlateTemperature"};
    const double limits[] = {50, 50, 20, 0, 0, 0, 0, 45};
    unsigned seen = 0;
    double sum = 0;
    for (JsonObjectConst item : p["data"].as<JsonArrayConst>()) {
        for (unsigned i = 0; i < 8; ++i) {
            JsonVariantConst a = item[keys[i]];
            if (a.isNull()) continue;
            if (seen & (1u << i) || !a.is<JsonArrayConst>() || a.size() != 1 ||
                !a[0].is<double>()) return false;
            double v = a[0].as<double>();
            if (!(v >= 0 && v <= limits[i])) return false;
            if (i < 3) sum += v;
            seen |= 1u << i;
        }
    }
    return seen == 255 && sum <= 100;
}

}  // namespace

void RadioPolicy::state(State s, uint32_t now) {
    if (s != State::Standby) return uncertain();
    if (now - stateAt_ > 3000) uncertain();
    idle_ = true;
    stateAt_ = now;
}

void RadioPolicy::power(JsonObjectConst p, uint32_t now) {
    if (now - powerAt_ > 1500) qualified_ = false;
    safe_ = idle_ && cool(p);
    if (!safe_) qualified_ = false;
    powerAt_ = now;
}

void RadioPolicy::voltage(uint32_t mv, uint32_t now) {
    if (now - voltageAt_ > 100) qualified_ = false;
    voltageAt_ = now;
    if (!voltageOk(mv) || !idle_ || !safe_ ||
        now - stateAt_ > 3000 || now - powerAt_ > 1500) {
        qualified_ = false;
        return;
    }
    if (!qualified_) since_ = now;
    qualified_ = true;
}

bool RadioPolicy::fresh(uint32_t now) const {
    return qualified_ && now - voltageAt_ <= 100 && now - stateAt_ <= 3000 && now - powerAt_ <= 1500;
}

}  // namespace dock
