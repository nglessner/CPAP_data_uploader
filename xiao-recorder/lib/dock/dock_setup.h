#pragma once

#include <ArduinoJson.h>
#include <stdint.h>
#include <string.h>

namespace dock {

// The request is a timestamp, zero when closed. Never queue a denied tap.
inline uint32_t setupTap(uint32_t request, bool allowed, uint32_t now) {
    return !request && allowed ? (now ? now : UINT32_MAX) : 0;
}

inline bool setupOpen(uint32_t request, bool allowed, uint32_t now) {
    return request && allowed && now - request < 180000;
}

struct Network {
    char ssid[33], password[64];

    bool valid() const {
        size_t n = strnlen(password, sizeof password);
        return ssid[0] && memchr(ssid, 0, sizeof ssid) && n >= 8 && n <= 63;
    }
};

// Stored as one NVS blob. The prior single-network blob is also readable.
struct Networks {
    static constexpr size_t LIMIT = 5;
    Network list[LIMIT];
    uint8_t count;

    size_t find(const char* name) const {
        for (size_t i = 0; i < count; ++i)
            if (!strcmp(list[i].ssid, name)) return i;
        return count;
    }

    bool save(const Network& network) {
        if (!network.valid()) return false;
        size_t index = find(network.ssid);
        if (index == LIMIT) return false;  // Explicitly forget one first.
        if (index == count) ++count;
        while (index > 0) {
            list[index] = list[index - 1];
            --index;
        }
        list[0] = network;
        return true;
    }

    bool forget(const char* name) {
        size_t index = find(name);
        if (index == count) return false;
        for (; index + 1 < count; ++index) list[index] = list[index + 1];
        list[--count] = {};
        return true;
    }

    bool valid() const {
        if (count > LIMIT) return false;
        for (size_t i = 0; i < count; ++i)
            if (!list[i].valid() || find(list[i].ssid) != i) return false;
        return true;
    }

    bool restore(const void* blob, size_t bytes) {
        *this = {};
        if (bytes == sizeof(Network)) {
            Network old{};
            memcpy(&old, blob, bytes);
            return save(old);
        }
        if (bytes != sizeof(Networks)) return false;
        memcpy(this, blob, bytes);
        if (valid()) return true;
        *this = {};
        return false;
    }

    bool fallback(const char* builtIn) const {
        return *builtIn && find(builtIn) == count;
    }
};

// The optional compiled network is last and never shadows a saved password.
struct JoinOrder {
    size_t index = 0, trying = 0;
    bool stay = false;
    uint32_t tried = 0, retryMs = 0;

    bool take(const Networks& networks, const char* builtIn, bool setupOnly,
              uint32_t now, const Network*& selected) {
        size_t total = networks.count + networks.fallback(builtIn);
        if (setupOnly || !total || now - tried < retryMs) return false;
        selected = index < networks.count ? &networks.list[index] : nullptr;
        trying = index;
        stay = false;
        index = (index + 1) % total;
        retryMs = index ? 1000 : 30000;
        tried = now;
        return true;
    }
    void joined() { stay = true; }
    // While the radio may not be on, and before a fault report. That has time for
    // one or two networks: begin at once, with the last one if it worked, else go on.
    void rest() {
        if (stay) index = trying;
        retryMs = 0;
    }
};

inline bool parseNetwork(const char* body, size_t len, Network& out) {
    JsonDocument d;
    if (len > 640 || deserializeJson(d, body, len, DeserializationOption::NestingLimit(1)) ||
        !d.is<JsonObject>() || d.size() != 2) return false;
    JsonString ssid = d["ssid"].as<JsonString>(), pass = d["password"].as<JsonString>();
    if (!ssid || !pass || !ssid.size() || ssid.size() > 32 || pass.size() < 8 ||
        pass.size() > 63 || strlen(ssid.c_str()) != ssid.size() ||
        strlen(pass.c_str()) != pass.size()) return false;
    memcpy(out.ssid, ssid.c_str(), ssid.size() + 1);
    memcpy(out.password, pass.c_str(), pass.size() + 1);
    return true;
}

}  // namespace dock
