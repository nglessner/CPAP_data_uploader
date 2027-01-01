#pragma once

#include <atomic>
#include <stddef.h>
#include <stdint.h>

namespace dock {

constexpr uint32_t REQUEST_ID = 0x383, RESPONSE_ID = 0x382;
constexpr size_t RX_DEPTH = 512, MAX_BODY = 4096, SLOTS = 8;

struct Frame {
    uint32_t id;
    uint8_t dlc;
    uint8_t data[8];
    bool extended, remote;
};

enum class Read : uint8_t { Version, Clock, State, Subscribe, Stream, Power, Serial };
constexpr size_t READS = 7;
// Only these fixed operations cross the sender boundary. No method, JSON,
// parameters, arbitration ID or frame flags are supplied by the caller.
using Output = bool (*)(const Frame&);
bool sendRead(Read op, uint32_t id, Output output);

struct Message {
    uint32_t at;
    size_t size;
    uint8_t body[MAX_BODY];
};

// One producer (RX drain), one consumer (JSON task). The producer never
// allocates, waits on the consumer or writes to the card.
class Drain {
  public:
    void receive(const Frame& frame, uint32_t now);
    void lost();  // queue/FIFO loss invalidates any incomplete datagram
    const Message* front() const;
    void pop();
    uint32_t waiting() const { return head_.load() - tail_.load(); }
    bool overflow() const { return loss_.load(); }
    bool sawBoot() const { return boot_.load(); }

    // Producer-owned diagnostics. Inspect on that task or after it stops.
    uint32_t repeats = 0, malformed = 0, crcErrors = 0, highWater = 0, frames = 0;

  private:
    void publish(uint32_t now);
    std::atomic<uint32_t> head_{0}, tail_{0};
    std::atomic<bool> loss_{false}, boot_{false};
    Message queue_[SLOTS], partial_;
    bool joining_ = false;
    uint32_t expected_ = 0, started_ = 0;
};

}  // namespace dock
