#pragma once

#include "dock_can.h"
#include "stream.h"
#include "dock_policy.h"

namespace dock {

// Only what can disturb the bus latches until a power-on reset. A lost
// reply, an error reply or a quiet stream is retried, never a reason to stop.
enum class Fault { None, Send, Transport };

struct Sink {
    virtual void inhibitRadio(bool always) = 0;  // else only what needs standby
    virtual bool request(Read op, uint32_t id) = 0;
    virtual void block(const as11::Bytes& bytes, uint64_t endMs, bool full) = 0;
    virtual void event(const std::string& json) = 0;
    virtual void endSession() = 0;
    virtual void mark(const char* why) = 0;  // put a status record on the card
    virtual ~Sink() = default;
};

// Protocol task only. Elapsed times are unsigned differences in milliseconds.
class Recorder {
  public:
    explicit Recorder(Sink& sink);
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;
    void begin(uint32_t now);
    void receive(const Message& m);
    void tick(uint32_t now);
    void stop(Fault reason = Fault::Transport);
    void describe(JsonObject out, uint32_t now) const;  // counters, no identifiers
    State state() const { return state_; }
    bool streaming() const { return streaming_; }
    Fault fault() const { return fault_; }
    RadioPolicy radio;
    uint32_t gaps = 0, badMessages = 0, stale = 0;
    uint32_t timeouts = 0, refused = 0, stalls = 0;

    // The first retry is immediate. A request that keeps failing slows down
    // to one a minute, and goes on for as long as the dock has power.
    static uint32_t backoff(unsigned misses) {
        if (misses < 2) return 0;
        return misses > 9 ? 60000 : 250u << (misses - 2);
    }

  private:
    struct Need { uint32_t since, wait; unsigned misses; bool done; };
    Need& need(Read op) { return need_[size_t(op)]; }
    bool due(Read op, uint32_t now) { return now - need(op).since >= need(op).wait; }
    bool holdFor(Read op, uint32_t now);
    void next(uint32_t now);
    void miss(Read op, uint32_t now);
    void watchStream(uint32_t now);
    void ask(Read op, uint32_t now);
    void reply(JsonObjectConst doc, uint32_t now);
    void notice(JsonObjectConst params, uint32_t now);
    void report(JsonObjectConst params, uint32_t now);
    void setState(State value, uint32_t now);
    void machineTime(uint64_t ms, uint32_t now) { machineMs_ = ms; machineAt_ = now; }
    void finish();
    Sink& sink_;
    as11::SecondAssembler assembler_;
    State state_ = State::Unknown;
    Fault fault_ = Fault::None;
    Need need_[READS] = {};
    bool begun_ = false, session_ = false, streaming_ = false;
    bool power_ = false, identified_ = false;
    bool first_ = false, stateChanged_ = false, pollNow_ = true;
    Read pending_ = Read::Version, missed_ = Read::Version;
    uint32_t next_ = 0, waiting_ = 0, sent_ = 0, polled_ = 0, ticked_ = 0;
    uint32_t subscription_ = 0, stream_ = 0, heard_ = 0, flowing_ = 0;
    bool notices_ = false, markDue_ = false;
    uint32_t marks_ = 0, markedAt_ = 0, machineAt_ = 0;
    std::string serial_;
    uint64_t expectedMs_ = 0, powerStamp_ = 0, machineMs_ = 0;
};

}  // namespace dock
