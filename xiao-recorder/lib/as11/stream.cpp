#include "stream.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace as11 {
namespace {

constexpr int FLOW = 1, MASK_PRESSURE = 2;

struct Key {
    const char* name;
    int channel;
};
const Key KEYS[] = {
    {"PatientFlow", 1}, {"MaskPressure", 2}, {"MaskPressure-TwoSecond", 3},
    {"InspiratoryPressure-TwoSecond", 4}, {"ExpiratoryPressure-TwoSecond", 5},
    {"Leak", 6}, {"_RR2", 7}, {"RespiratoryRate", 7}, {"_TD2", 8}, {"TidalVolume", 8},
    {"_MV2", 9}, {"MinuteVentilation", 9}, {"SnoreIndex", 10}, {"FlowLimitation", 11},
    {"SpO2", 12}, {"HeartRate", 13}, {"_TGT", 14},
};
// Stored value = reading * scale, by channel id.
const double SCALE[] = {0, 1000, 100, 100, 100, 100, 1000, 10, 1000, 100, 100, 1000, 10, 1, 100};

int channelOf(const char* key) {
    for (const Key& k : KEYS)
        if (!strcmp(k.name, key)) return k.channel;
    return 0;
}

int64_t daysFromCivil(int y, int m, int d) {
    y -= m <= 2;
    int era = y / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097LL + doe - 719468;
}

void put(Bytes& out, uint64_t v, int bytes) {
    for (int i = 0; i < bytes; i++) out.push_back(v >> (8 * i));
}

void putChannel(Bytes& out, int id, int cadence, const int16_t* values, int count) {
    out.push_back(id);
    out.push_back(cadence);
    put(out, count, 2);
    for (int i = 0; i < count; i++) put(out, (uint16_t)values[i], 2);
}

}  // namespace

uint64_t isoToMs(const char* s) {
    int y, mo, d, h, mi, se, used = 0;
    if (!s || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &se, &used) != 6) return 0;
    if (y < 1970 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || se > 60) return 0;
    int ms = 0;
    if (s[used] == '.') {
        int scale = 100;
        for (const char* p = s + used + 1; *p >= '0' && *p <= '9'; p++, scale /= 10) ms += (*p - '0') * scale;
    }
    return ((daysFromCivil(y, mo, d) * 24 + h) * 60 + mi) * 60000ULL + se * 1000ULL + ms;
}

int16_t quantise(int channel, JsonVariantConst value) {
    if (!value.is<double>()) return NO_VALUE;
    // ArduinoJson keeps short numbers as floats. Rounding to five places gets
    // the decimal back, so halves round the way the reference rounds them.
    double x = round(value.as<double>() * 1e5) / 1e5 * SCALE[channel];
    if (isnan(x)) return NO_VALUE;
    if (x > 32767) return 32767;
    if (x < -32767) return -32767;
    return lround(x);
}

void SecondAssembler::reset() {
    startMs_ = 0;
    intervalMs_ = INTERVAL_MS;
    count_ = 0;
    memset(hasSlow_, 0, sizeof hasSlow_);
}

void SecondAssembler::flush() {
    if (startMs_ && count_) {
        Bytes b = {'C', 'D', 'S', '1', 1, 2};
        for (bool has : hasSlow_) b[5] += has;
        put(b, intervalMs_, 2);
        put(b, startMs_, 8);
        b.push_back(serial_.size());
        b.insert(b.end(), serial_.begin(), serial_.end());
        putChannel(b, FLOW, 0, flow_, count_);
        putChannel(b, MASK_PRESSURE, 0, press_, count_);
        for (int id = 3; id < CHANNELS; id++)
            if (hasSlow_[id]) putChannel(b, id, 1, &slow_[id], 1);
        sink_(b, startMs_ + count_ * intervalMs_, count_ == FAST);
    }
    reset();
}

void SecondAssembler::onStreamData(JsonObjectConst params) {
    uint64_t start = isoToMs(params["startTime"]);
    int interval = params["intervalMs"] | INTERVAL_MS;
    if (!start || interval <= 0) return;

    int16_t flow[8], press[8], slow[CHANNELS];
    bool has[CHANNELS] = {};
    int nFlow = 0, nPress = 0;
    for (JsonObjectConst obj : params["data"].as<JsonArrayConst>()) {
        for (JsonPairConst kv : obj) {
            int ch = channelOf(kv.key().c_str());
            if (!ch) continue;
            for (JsonVariantConst v : kv.value().as<JsonArrayConst>()) {
                int16_t q = quantise(ch, v);
                if (ch == FLOW) {
                    if (nFlow < 8) flow[nFlow++] = q;
                } else if (ch == MASK_PRESSURE) {
                    if (nPress < 8) press[nPress++] = q;
                } else if (q != NO_VALUE) {
                    slow[ch] = q;
                    has[ch] = true;
                }
            }
        }
    }
    int n = nFlow > nPress ? nFlow : nPress;
    if (!n) return;
    while (nFlow < n) flow[nFlow++] = NO_VALUE;
    while (nPress < n) press[nPress++] = NO_VALUE;

    if (startMs_) {
        int64_t expected = startMs_ + count_ * intervalMs_;
        if (llabs((int64_t)start - expected) > intervalMs_ * 2) flush();
    }
    if (!startMs_) {
        startMs_ = start;
        intervalMs_ = interval;
    }
    auto takeSlow = [&] {
        for (int id = 3; id < CHANNELS; id++)
            if (has[id]) {
                slow_[id] = slow[id];
                hasSlow_[id] = true;
                has[id] = false;
            }
    };
    for (int i = 0; i < n; i++) {
        flow_[count_] = flow[i];
        press_[count_++] = press[i];
        if (count_ == FAST) {
            takeSlow();
            flush();
            startMs_ = start + (i + 1) * interval;
            intervalMs_ = interval;
        }
    }
    if (!count_) {
        startMs_ = 0;
        return;
    }
    takeSlow();
}

}  // namespace as11
