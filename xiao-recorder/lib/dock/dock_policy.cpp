#include "dock_policy.h"

#include <string.h>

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

void RadioPolicy::voltage(bool ok, uint32_t now) {
    if (now - voltageAt_ > 100) qualified_ = false;
    voltageAt_ = now;
    if (!ok || !idle_ || !safe_ ||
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

const char* faultType(const char* gate) {
    for (auto bus : {"bus-off", "bus-errors", "stuck-dominant", "send-failed"})
        if (!strcmp(gate, bus)) return "bus";
    return strcmp(gate, "supply") ? "dock" : "supply";
}

bool FaultReport::lasting(Kind kind, bool present, uint32_t now) {
    Item& i = items_[kind];
    if (!present || !i.present) i.since = now;
    i.present = present;
    if (i.told && now - i.toldAt >= REPEAT_MS) i.told = i.due = false;
    if (!present || i.told || now - i.since < LASTING_MS) return false;
    i.told = i.due = true;
    i.tries = 0;
    i.toldAt = now;
    return true;
}

void FaultReport::stopped() {
    end();
    items_[Card].due = items_[Supply].due = false;
    items_[Stop].due = true;
}

void FaultReport::begin(Kind kind, uint32_t now) {
    current_ = kind;
    trying_ = resting_ = true;
    triedAt_ = now;
    ++items_[kind].tries;
    ++kept_;
}

void FaultReport::end() {
    if (trying_ && current_ != Stop) --kept_;
    trying_ = false;
}

bool FaultReport::update(bool supplyOk, bool undisturbed, uint32_t now) {
    if (!supplyOk || !steady_) steadyAt_ = now;
    steady_ = supplyOk;
    if (now - quietAt_ >= QUIET_MS) quiet_ = false;
    if (now - triedAt_ >= AGAIN_MS) resting_ = false;
    bool may = supplyOk && undisturbed && !quiet_;
    if (trying_ && (!may || now - triedAt_ >= TRY_MS)) end();
    if (trying_ || !may || resting_ || now - steadyAt_ < STEADY_MS) return trying_;
    for (Kind kind : {Stop, Card, Supply})
        if (items_[kind].due && left(kind)) {
            begin(kind, now);
            break;
        }
    return trying_;
}

bool FaultReport::gaveUp() const {
    for (Kind kind : {Stop, Card, Supply})
        if (items_[kind].due && !left(kind) && !(trying_ && current_ == kind)) return true;
    return false;
}

}  // namespace dock
