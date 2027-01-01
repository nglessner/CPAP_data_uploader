#include "dock_can.h"

#include <stdio.h>
#include <string.h>
#include "frame.h"

namespace dock {
namespace {

// Deliberately private. There is no general-purpose transmit API.
bool split(const uint8_t* body, size_t size, Output output) {
    Frame f = {};
    f.id = REQUEST_ID;
    size_t at = 0;
    if (size <= 7) {
        f.data[0] = 3;
        memcpy(f.data + 1, body, size);
        f.dlc = 1 + size;
        return output(f);
    }
    f.data[0] = 1;
    uint32_t crc = as11::crc32(body, size);
    for (int i = 0; i < 4; ++i) f.data[i + 1] = crc >> (8 * i);
    memcpy(f.data + 5, body, 3);
    f.dlc = 8;
    if (!output(f)) return false;
    at = 3;
    while (at < size) {
        size_t n = size - at > 7 ? 7 : size - at;
        f.data[0] = at + n == size ? 2 : 0;
        memcpy(f.data + 1, body + at, n);
        f.dlc = n + 1;
        if (!output(f)) return false;
        at += n;
    }
    return true;
}

}  // namespace

bool sendRead(Read op, uint32_t id, Output output) {
    if (!id || !output) return false;
    const char* method;
    const char* params = "";
    switch (op) {
        case Read::Version: method = "GetVersion"; break;
        case Read::Clock: method = "GetDateTime"; break;
        case Read::State:
            method = "Get";
            params = R"(,"params":["FGState"])";
            break;
        case Read::Subscribe:
            method = "SubscribeEvent";
            params = R"(,"params":{"dataIds":["FGState","TherapyEvents-RespiratoryEvents","UsageEvents-TherapyStatusEvents"]})";
            break;
        case Read::Stream:
            method = "StartStream";
            params = R"(,"params":{"dataIds":["_RFL","_MKP","_MKF","_MKI","_MKE","_LKF","_RR2","_TD2","_MV2","_SNI","_FFL","_HRT","_SAO"],"sampleIntervalMs":40,"reportIntervalMs":200})";
            break;
        case Read::Power:
            method = "StartStream";
            params = R"(,"params":{"dataIds":["_HCL","_HTL","_APC","_ATC","_PCS","_TCS","_CUR","_HPT"],"sampleIntervalMs":1000,"reportIntervalMs":1000})";
            break;
        case Read::Serial:
            // GetVersion does not carry it over CAN. Same read as over Bluetooth.
            method = "Get";
            params = R"(,"params":["SerialNumber"])";
            break;
        default: return false;
    }
    char body[320];
    int n = snprintf(body, sizeof body, R"({"jsonrpc":"%s","method":"%s","id":%lu%s})",
                     op == Read::Version ? "2.0" : "1.0", method, (unsigned long)id, params);
    return n > 0 && (size_t)n < sizeof body && split((const uint8_t*)body, n, output);
}

void Drain::lost() {
    joining_ = false;
    loss_.store(true);
}

void Drain::receive(const Frame& f, uint32_t now) {
    ++frames;
    if (joining_ && now - started_ >= 250) {
        joining_ = false;
        ++malformed;
    }
    if (f.extended || f.remote || f.dlc == 0 || f.dlc > 8) {
        if (f.id == RESPONSE_ID) joining_ = false;
        ++malformed;
        return;
    }
    if (f.id == 0x796) { ++repeats; return; }
    if (f.id == 0x2c8) { boot_.store(true); return; }
    if (f.id != RESPONSE_ID) return;

    const uint8_t kind = f.data[0] & 3;
    if (kind == 1 || kind == 3) {
        if (joining_) ++malformed;
        joining_ = false;
        partial_.size = 0;
    }
    if (kind == 1) {
        if (f.dlc != 8) { ++malformed; return; }
        expected_ = 0;
        for (int i = 0; i < 4; ++i) expected_ |= uint32_t(f.data[i + 1]) << (8 * i);
        started_ = now;
        joining_ = true;
    } else if ((kind != 3 && !joining_) || f.dlc < 2 || (kind == 0 && f.dlc != 8)) {
        joining_ = false;
        ++malformed;
        return;
    }
    size_t offset = kind == 1 ? 5 : 1;
    size_t count = f.dlc - offset;
    if (count > MAX_BODY - partial_.size) {
        joining_ = false;
        ++malformed;
        return;
    }
    memcpy(partial_.body + partial_.size, f.data + offset, count);
    partial_.size += count;
    if (kind == 2 || kind == 3) {
        joining_ = false;
        if (kind == 2 && as11::crc32(partial_.body, partial_.size) != expected_) {
            ++crcErrors;
            return;
        }
        publish(now);
    }
}

void Drain::publish(uint32_t now) {
    uint32_t head = head_.load(std::memory_order_relaxed);
    uint32_t used = head - tail_.load(std::memory_order_acquire);
    if (used >= SLOTS) { lost(); return; }
    Message& m = queue_[head % SLOTS];
    m.at = now;
    m.size = partial_.size;
    memcpy(m.body, partial_.body, m.size);
    if (used + 1 > highWater) highWater = used + 1;
    head_.store(head + 1, std::memory_order_release);
}

const Message* Drain::front() const {
    uint32_t tail = tail_.load(std::memory_order_relaxed);
    return tail == head_.load(std::memory_order_acquire) ? nullptr : &queue_[tail % SLOTS];
}

void Drain::pop() {
    tail_.fetch_add(1, std::memory_order_release);
}

}  // namespace dock
