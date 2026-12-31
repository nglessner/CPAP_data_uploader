#include "dock_recorder.h"

#include <string.h>

namespace dock {
namespace {

State parseState(const char* value) {
    if (value && !strcmp(value, "Therapy")) return State::Therapy;
    if (value && !strcmp(value, "Standby")) return State::Standby;
    return State::Unknown;
}

bool accepted(JsonObjectConst reply, const char* name) {
    for (JsonObjectConst entry : reply["dataIds"].as<JsonArrayConst>())
        if (entry["dataId"] == name) return entry["valid"] == true;
    return false;
}

}  // namespace

Recorder::Recorder(Sink& sink)
    : sink_(sink), assembler_([this](const as11::Bytes& bytes, uint64_t end, bool full) {
        sink_.block(bytes, end, full);
    }) {}

void Recorder::begin(uint32_t now) {
    if (begun_ || fault_ != Fault::None) return;
    begun_ = true;
    ask(Read::Version, now);
}

void Recorder::ask(Read op, uint32_t now) {
    if (waiting_ || fault_ != Fault::None) return;
    if (++next_ == 0) ++next_;
    waiting_ = next_;
    pending_ = op;
    sent_ = now;
    stateChanged_ = false;
    if (op == Read::State) {
        polled_ = now;
        pollNow_ = false;
    }
    if (!sink_.request(op, waiting_)) stop(Fault::Send);
}

void Recorder::finish() {
    streaming_ = false;
    expectedMs_ = 0;
    if (session_) {
        assembler_.flush();
        sink_.endSession();
        session_ = false;
    }
}

void Recorder::stop(Fault reason) {
    if (fault_ != Fault::None) return;
    sink_.inhibitRadio();
    radio.uncertain();
    fault_ = reason;
    waiting_ = 0;
    state_ = State::Unknown;
    finish();
}

void Recorder::setState(State value, uint32_t now) {
    if (waiting_ && pending_ == Read::State) stateChanged_ = true;
    if (value != State::Standby) sink_.inhibitRadio();
    radio.state(value, now);
    if (state_ != value) {
        // An event can overtake a stream reply. Retire its ID immediately.
        if (waiting_ && (pending_ == Read::Stream || pending_ == Read::Power)) waiting_ = 0;
        power_ = false;
        if (value != State::Therapy) finish();
        state_ = value;
    }
    if (value == State::Therapy && !session_) {
        session_ = true;
        ask(Read::Stream, now);
    } else if (value == State::Standby && !power_) {
        ask(Read::Power, now);
    }
}

void Recorder::tick(uint32_t now) {
    if (!begun_ || fault_ != Fault::None) return;
    if (waiting_) {
        if (now - sent_ < 1000) return;
        waiting_ = 0;
        if (pending_ == Read::Version && discoveryRetries_++ < 2) ask(Read::Version, now);
        else stop(Fault::Timeout);
        return;
    }
    if (!subscribed_) return;
    if (pollNow_) {
        ask(Read::State, now);
    } else if (state_ == State::Standby && !power_) {
        ask(Read::Power, now);
    } else if (state_ == State::Therapy && !streaming_) {
        ask(Read::Stream, now);
    } else if ((streaming_ && now - heard_ >= (first_ ? 3000u : 600u)) ||
               (power_ && now - heard_ >= 2500)) {
        radio.uncertain();
        ++gaps;
        assembler_.flush();
        streaming_ = false;
        expectedMs_ = 0;
        // Rolling limit, including across short therapy breaks.
        if (used_ == 2 && now - restarts_[0] < 300000) return stop(Fault::Conflict);
        if (used_ == 2) { restarts_[0] = restarts_[1]; --used_; }
        restarts_[used_++] = now;
        power_ = false;
        ask(state_ == State::Therapy ? Read::Stream : Read::Power, now);
    } else if (now - polled_ >= 2000) {
        ask(Read::State, now);
    }
}

void Recorder::receive(const Message& m) {
    if (!begun_ || fault_ != Fault::None) return;
    JsonDocument doc;
    if (m.size > MAX_BODY || deserializeJson(doc, m.body, m.size, DeserializationOption::NestingLimit(10))
        || !doc.is<JsonObject>()) {
        radio.uncertain();
        ++badMessages;
        return;
    }
    if (doc["method"] == "StreamData") report(doc["params"], m.at);
    else if (doc["method"] == "EventNotification") notice(doc["params"], m.at);
    else if (!doc["method"].isNull() || !waiting_ || !doc["id"].is<uint32_t>() || doc["id"].as<uint32_t>() != waiting_)
        ++stale;
    else reply(doc.as<JsonObjectConst>(), m.at);
}

void Recorder::reply(JsonObjectConst doc, uint32_t now) {
    waiting_ = 0;
    JsonObjectConst result = doc["result"].as<JsonObjectConst>();
    if (!doc["error"].isNull()) {
        if (pending_ != Read::State) return stop(Fault::Reply);
        result = doc["error"]["data"].as<JsonObjectConst>();
    }
    if (!result) return stop(Fault::Reply);
    switch (pending_) {
        case Read::Version: ask(Read::Clock, now); break;
        case Read::Clock:
            // Machine time is not a UTC reference.
            ask(Read::Subscribe, now);
            break;
        case Read::Subscribe:
            if (!result["subscriptionId"].is<uint32_t>() || !accepted(result, "FGState") ||
                !accepted(result, "TherapyEvents-RespiratoryEvents") ||
                !accepted(result, "UsageEvents-TherapyStatusEvents")) return stop(Fault::Reply);
            subscription_ = result["subscriptionId"];
            subscribed_ = true;
            ask(Read::State, now);
            break;
        case Read::State:
            if (!stateChanged_) setState(parseState(result["FGState"]), now);
            if (!doc["error"].isNull()) radio.uncertain();
            break;
        case Read::Power:
            if (!result["streamId"].is<uint32_t>()) return stop(Fault::Reply);
            for (auto key : {"_HCL", "_HTL", "_APC", "_ATC", "_PCS", "_TCS", "_CUR", "_HPT"})
                if (!accepted(result, key)) return stop(Fault::Reply);
            stream_ = result["streamId"];
            powerStamp_ = 0;
            power_ = true;
            heard_ = now;
            break;
        case Read::Stream:
            if (!result["streamId"].is<uint32_t>() || !accepted(result, "_RFL") ||
                !accepted(result, "_MKP")) return stop(Fault::Reply);
            stream_ = result["streamId"];
            heard_ = now;
            first_ = streaming_ = true;
            break;
    }
}

void Recorder::notice(JsonObjectConst p, uint32_t now) {
    if (!subscribed_ || !p["subscriptionId"].is<uint32_t>() || p["subscriptionId"] != subscription_) {
        radio.uncertain();
        ++stale;
        return;
    }
    JsonArrayConst events = p["events"].as<JsonArrayConst>();
    if (!events.size()) {
        setState(State::Unknown, now);
        pollNow_ = true;
    }
    for (JsonObjectConst e : events) {
        if (p["dataId"] == "FGState") {
            setState(parseState(e["value"]), now);
            if (state_ == State::Unknown) pollNow_ = true;
        } else if (p["dataId"] == "UsageEvents-TherapyStatusEvents") {
            if (e["event"] == "TherapyStart" || e["event"] == "TherapyStop") {
                radio.uncertain();
                if (e["event"] == "TherapyStop") setState(State::Unknown, now);
                else setState(State::Therapy, now);
                pollNow_ = true;
            }
        } else if (p["dataId"] == "TherapyEvents-RespiratoryEvents" &&
                   (e["event"] | "")[0] && as11::isoToMs(e["reportTime"])) {
            JsonDocument out;
            out["event"] = e["event"];
            out["reportTime"] = e["reportTime"];
            out["durationSeconds"] = (int)(e["durationSeconds"] | -1.0);
            out["backdateSeconds"] = (int)(e["backdateSeconds"] | -1.0);
            out["historical"] = false;
            std::string line;
            serializeJson(out, line);
            sink_.event(line);
        }
    }
}

void Recorder::report(JsonObjectConst p, uint32_t now) {
    if ((!streaming_ && !power_) || !p["streamId"].is<uint32_t>() || p["streamId"] != stream_) {
        radio.uncertain();
        ++stale;
        return;
    }
    if (power_) {
        uint64_t stamp = as11::isoToMs(p["startTime"]);
        if (!stamp || stamp <= powerStamp_) {
            radio.uncertain();
            ++stale;
            return;
        }
        powerStamp_ = stamp;
        radio.power(p, now);
        heard_ = now;
        return;
    }
    uint64_t start = as11::isoToMs(p["startTime"]);
    size_t flow = 0, pressure = 0;
    for (JsonObjectConst item : p["data"].as<JsonArrayConst>()) {
        flow += item["PatientFlow"].as<JsonArrayConst>().size();
        pressure += item["MaskPressure"].as<JsonArrayConst>().size();
    }
    if (!start || p["intervalMs"] != as11::INTERVAL_MS || !flow || flow > 5 || flow != pressure) {
        radio.uncertain();
        ++badMessages;
        return;
    }
    // Machine report timestamps jitter by a few ms even at a fixed cadence.
    constexpr uint64_t halfSample = as11::INTERVAL_MS / 2;
    if (expectedMs_ && start + halfSample < expectedMs_) { ++stale; return; }
    if (expectedMs_ && start > expectedMs_ + halfSample) {
        ++gaps;
        assembler_.flush();
    }
    expectedMs_ = start + flow * as11::INTERVAL_MS;
    heard_ = now;
    first_ = false;
    assembler_.onStreamData(p);
}

}  // namespace dock
