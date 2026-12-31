#pragma once

#include "dock_can.h"
#include "stream.h"
#include "dock_policy.h"

namespace dock {

enum class Fault { None, Send, Timeout, Reply, Conflict, Transport };

struct Sink {
    virtual void inhibitRadio() = 0;
    virtual bool request(Read op, uint32_t id) = 0;
    virtual void block(const as11::Bytes& bytes, uint64_t endMs, bool full) = 0;
    virtual void event(const std::string& json) = 0;
    virtual void endSession() = 0;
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
    State state() const { return state_; }
    bool streaming() const { return streaming_; }
    Fault fault() const { return fault_; }
    RadioPolicy radio;
    uint32_t gaps = 0, badMessages = 0, stale = 0;

  private:
    void ask(Read op, uint32_t now);
    void reply(JsonObjectConst doc, uint32_t now);
    void notice(JsonObjectConst params, uint32_t now);
    void report(JsonObjectConst params, uint32_t now);
    void setState(State value, uint32_t now);
    void finish();
    Sink& sink_;
    as11::SecondAssembler assembler_;
    State state_ = State::Unknown;
    Fault fault_ = Fault::None;
    bool begun_ = false, subscribed_ = false, session_ = false, streaming_ = false;
    bool power_ = false;
    bool first_ = false, stateChanged_ = false, pollNow_ = false;
    Read pending_ = Read::Version;
    uint32_t next_ = 0, waiting_ = 0, sent_ = 0, polled_ = 0;
    uint32_t subscription_ = 0, stream_ = 0, heard_ = 0, discoveryRetries_ = 0;
    uint32_t restarts_[2] = {};
    unsigned used_ = 0;
    uint64_t expectedMs_ = 0, powerStamp_ = 0;
};

}  // namespace dock
