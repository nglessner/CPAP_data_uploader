// AirSense 11 framing: magic(4) type(2) length(2) payload-crc(4) header-crc(4)
// payload, all little-endian. Ported from hms-cpap's As11Protocol by way of
// cpap-relay (both MIT, see ../../NOTICE).
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <vector>

namespace as11 {

using Bytes = std::vector<uint8_t>;

constexpr uint16_t APP_PLAIN = 0x0393;
constexpr uint16_t APP_ENCRYPTED = 0x0397;
constexpr uint16_t ENCRYPTED_BIT = 0x0004;
constexpr size_t HEADER_LEN = 16;

uint32_t crc32(const uint8_t* data, size_t len);
Bytes buildFrame(uint16_t type, const Bytes& payload);

struct Frame {
    uint16_t type;
    Bytes payload;
};

// Joins notifications into frames. A frame with a bad CRC is dropped and
// reading resumes at the next magic.
class Reassembler {
  public:
    void reset() { buf_.clear(); }
    void feed(const uint8_t* data, size_t len);
    bool next(Frame& out);

  private:
    bool headerOk(size_t at) const;
    void drop(size_t n) { buf_.erase(buf_.begin(), buf_.begin() + n); }
    Bytes buf_;
};

}  // namespace as11
