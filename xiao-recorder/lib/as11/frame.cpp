#include "frame.h"

#include <string.h>
#include <algorithm>

namespace as11 {
namespace {

const uint8_t MAGIC[4] = {0xBE, 0xBA, 0xFE, 0xCA};
constexpr size_t MAX_FRAME = HEADER_LEN + 0xFFFF;

uint16_t u16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t u32(const uint8_t* p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }
void put16(uint8_t* p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
void put32(uint8_t* p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

}  // namespace

uint32_t crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFF;
    while (len--) {
        crc ^= *data++;
        for (int i = 0; i < 8; i++) crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1));
    }
    return ~crc;
}

Bytes buildFrame(uint16_t type, const Bytes& payload) {
    if (payload.size() > 0xFFFF) return {};
    Bytes out(HEADER_LEN);
    memcpy(out.data(), MAGIC, 4);
    put16(&out[4], type);
    put16(&out[6], payload.size());
    put32(&out[8], crc32(payload.data(), payload.size()));
    put32(&out[12], crc32(&out[4], 8));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

void Reassembler::feed(const uint8_t* data, size_t len) {
    if (len > MAX_FRAME) return;
    if (buf_.size() + len > MAX_FRAME) drop(buf_.size() + len - MAX_FRAME);
    buf_.insert(buf_.end(), data, data + len);
}

bool Reassembler::headerOk(size_t at) const {
    return crc32(&buf_[at + 4], 8) == u32(&buf_[at + 12]);
}

bool Reassembler::next(Frame& out) {
    for (;;) {
        auto it = std::search(buf_.begin(), buf_.end(), MAGIC, MAGIC + 4);
        if (it == buf_.end()) {
            if (buf_.size() > 3) drop(buf_.size() - 3);
            return false;
        }
        buf_.erase(buf_.begin(), it);
        if (buf_.size() < HEADER_LEN) return false;
        if (!headerOk(0)) {
            drop(1);
            continue;
        }
        size_t len = u16(&buf_[6]);
        if (buf_.size() < HEADER_LEN + len) {
            // Part of this frame may have been lost. If a later valid header
            // is already here, give up on this one.
            size_t at = 1;
            for (; at + HEADER_LEN <= buf_.size(); at++)
                if (!memcmp(&buf_[at], MAGIC, 4) && headerOk(at)) break;
            if (at + HEADER_LEN > buf_.size()) return false;
            drop(at);
            continue;
        }
        if (crc32(buf_.data() + HEADER_LEN, len) != u32(&buf_[8])) {
            drop(1);
            continue;
        }
        out.type = u16(&buf_[4]);
        out.payload.assign(buf_.begin() + HEADER_LEN, buf_.begin() + HEADER_LEN + len);
        drop(HEADER_LEN + len);
        return true;
    }
}

}  // namespace as11
