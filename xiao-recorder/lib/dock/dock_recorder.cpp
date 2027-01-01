#include "dock_recorder.h"

#include <ctype.h>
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
    ticked_ = now;
    next(now);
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
        sink_.mark("session");
        sink_.endSession();
        session_ = false;
    }
}

void Recorder::stop(Fault reason) {
    if (fault_ != Fault::None) return;
    sink_.inhibitRadio(true);
    radio.uncertain();
    fault_ = reason;
    waiting_ = 0;
    state_ = State::Unknown;
    finish();
    sink_.mark("lockout");
}

void Recorder::miss(Read op, uint32_t now) {
    Need& n = need(op);
    n = {now, backoff(n.misses + 1), n.misses + 1, false};
    if (op == Read::State) pollNow_ = true;
    // A question that is not about the machine's state says nothing against it.
    if (op == Read::State || op == Read::Stream || op == Read::Power) radio.uncertain();
    missed_ = op;
    markDue_ = true;
}

void Recorder::setState(State value, uint32_t now) {
    if (waiting_ && pending_ == Read::State) stateChanged_ = true;
    if (value != State::Standby) sink_.inhibitRadio(value == State::Therapy && state_ != value);
    radio.state(value, now);
    if (state_ != value) {
        // An event can overtake a stream reply. Retire its ID immediately.
        if (waiting_ && (pending_ == Read::Stream || pending_ == Read::Power)) waiting_ = 0;
        power_ = false;
        if (value != State::Therapy) finish();
        state_ = value;
        need(Read::Stream) = need(Read::Power) = {};
    }
    if (value == State::Therapy && !session_) {
        session_ = true;
        // Never changes within a session: the server refuses a mixed one.
        assembler_.setSerial(serial_);
        identified_ = !serial_.empty();
        ask(Read::Stream, now);
    } else if (value == State::Standby && !power_ && due(Read::Power, now)) {
        ask(Read::Power, now);
    }
}

// True while a start-up question still holds up the ones after it. After
// three tries the dock records without the answer.
bool Recorder::holdFor(Read op, uint32_t now) {
    if (need(op).done || need(op).misses >= 3) return false;
    if (due(op, now)) ask(op, now);
    return true;
}

void Recorder::next(uint32_t now) {
    if (waiting_ || fault_ != Fault::None) return;
    for (Read op : {Read::Version, Read::Clock, Read::Serial, Read::Subscribe})
        if (holdFor(op, now)) return;
    bool therapy = state_ == State::Therapy;
    if (pollNow_ && due(Read::State, now)) ask(Read::State, now);
    else if (therapy && !streaming_ && due(Read::Stream, now)) ask(Read::Stream, now);
    else if (state_ == State::Standby && !power_ && due(Read::Power, now)) ask(Read::Power, now);
    // The radio needs fresh proof of standby. While recording, the stream and
    // the stop notice say more than a poll, and every frame sent is a risk.
    else if (now - polled_ >= (streaming_ ? 10000u : 2000u) && due(Read::State, now)) ask(Read::State, now);
    // Unanswered, these take a second, and the proof of standby may not get
    // three seconds old. So only ask with time to spare before the next poll.
    else if (now - polled_ >= 1500) return;
    else if (!need(Read::Subscribe).done && due(Read::Subscribe, now)) ask(Read::Subscribe, now);
    else if (!need(Read::Serial).done && !therapy && due(Read::Serial, now)) ask(Read::Serial, now);
}

void Recorder::watchStream(uint32_t now) {
    uint32_t quiet = now - heard_;
    if ((streaming_ && quiet >= (first_ ? 3000u : 600u)) || (power_ && quiet >= 2500)) {
        Read op = streaming_ ? Read::Stream : Read::Power;
        ++stalls;
        ++gaps;
        assembler_.flush();
        streaming_ = power_ = false;
        expectedMs_ = 0;
        miss(op, now);
    } else if ((streaming_ || power_) && now - flowing_ >= 300000) {
        // Only a stream that lasts clears the backoff, or two recorders
        // would take it from each other all night.
        need(streaming_ ? Read::Stream : Read::Power).misses = 0;
    }
}

void Recorder::tick(uint32_t now) {
    if (!begun_ || fault_ != Fault::None) return;
    ticked_ = now;
    watchStream(now);
    if (waiting_ && now - sent_ >= 1000) {
        waiting_ = 0;
        ++timeouts;
        miss(pending_, now);
    }
    next(now);
    // One marker a minute, then one an hour. The counters in it miss nothing.
    if (markDue_ && fault_ == Fault::None && (!marks_ || now - markedAt_ >= (marks_ < 10 ? 60000u : 3600000u))) {
        ++marks_;
        markDue_ = false;
        markedAt_ = now;
        sink_.mark("trouble");
    }
}

void Recorder::describe(JsonObject out, uint32_t now) const {
    static const char* const names[READS] = {"version", "clock", "state", "subscribe", "stream", "power", "serial"};
    if (machineMs_) out["machineMs"] = machineMs_ + (now - machineAt_);
    out["fault"] = fault_ == Fault::None ? "none" : fault_ == Fault::Send ? "send" : "transport";
    if (timeouts || refused || stalls) out["last"] = names[size_t(missed_)];
    out["identified"] = session_ ? identified_ : !serial_.empty();
    out["requests"] = next_;
    out["timeouts"] = timeouts;
    out["refused"] = refused;
    out["stalls"] = stalls;
    out["gaps"] = gaps;
    out["bad"] = badMessages;
    out["stale"] = stale;
}

void Recorder::receive(const Message& m) {
    if (!begun_ || fault_ != Fault::None) return;
    // Stamped by the other core, so it can be just older than the last tick.
    const uint32_t now = int32_t(m.at - ticked_) < 0 ? ticked_ : m.at;
    JsonDocument doc;
    if (m.size > MAX_BODY || deserializeJson(doc, m.body, m.size, DeserializationOption::NestingLimit(10))
        || !doc.is<JsonObject>()) {
        radio.uncertain();
        ++badMessages;
        return;
    }
    if (doc["method"] == "StreamData") report(doc["params"], now);
    else if (doc["method"] == "EventNotification") notice(doc["params"], now);
    else if (!doc["method"].isNull() || !waiting_ || !doc["id"].is<uint32_t>() || doc["id"].as<uint32_t>() != waiting_)
        ++stale;
    else reply(doc.as<JsonObjectConst>(), now);
}

void Recorder::reply(JsonObjectConst doc, uint32_t now) {
    waiting_ = 0;
    const Read op = pending_;
    bool error = !doc["error"].isNull();
    // A read of several values can fail for one and still hold the rest.
    JsonObjectConst result = (error ? doc["error"]["data"] : doc["result"]).as<JsonObjectConst>();
    bool ok = !error && result;
    switch (op) {
        case Read::Version: break;
        case Read::Clock: {
            // Machine time is not a UTC reference.
            uint64_t ms = as11::isoToMs(result["dateTime"]);
            if (ms) machineTime(ms, now);
            break;
        }
        case Read::Serial: {
            // Never logged, and never in a status record.
            JsonString value = result["SerialNumber"].as<JsonString>();
            ok = value && value.size() && value.size() <= 32;
            for (size_t i = 0; ok && i < value.size(); ++i) ok = isalnum((unsigned char)value.c_str()[i]);
            if (ok) serial_.assign(value.c_str(), value.size());
            break;
        }
        case Read::Subscribe:
            ok = ok && result["subscriptionId"].is<uint32_t>();
            if (!ok) break;
            subscription_ = result["subscriptionId"];
            notices_ = accepted(result, "FGState") && accepted(result, "UsageEvents-TherapyStatusEvents");
            // Asking again would leave a subscription behind each time.
            for (auto id : {"FGState", "TherapyEvents-RespiratoryEvents", "UsageEvents-TherapyStatusEvents"})
                if (!accepted(result, id)) { ++refused; missed_ = op; markDue_ = true; }
            break;
        case Read::State: {
            const char* value = result["FGState"];
            ok = value;
            if (ok && !stateChanged_) setState(parseState(value), now);
            if (error) radio.uncertain();
            break;
        }
        case Read::Power:
            ok = ok && result["streamId"].is<uint32_t>();
            for (auto key : {"_HCL", "_HTL", "_APC", "_ATC", "_PCS", "_TCS", "_CUR", "_HPT"})
                ok = ok && accepted(result, key);
            if (!ok) break;
            stream_ = result["streamId"];
            powerStamp_ = 0;
            power_ = true;
            heard_ = flowing_ = now;
            break;
        case Read::Stream:
            ok = ok && result["streamId"].is<uint32_t>() && accepted(result, "_RFL") && accepted(result, "_MKP");
            if (!ok) break;
            stream_ = result["streamId"];
            heard_ = flowing_ = now;
            first_ = streaming_ = true;
            break;
    }
    if (!ok) {
        ++refused;
        miss(op, now);
    } else if (op != Read::Stream && op != Read::Power) {
        need(op) = {now, 0, 0, true};
    }
    next(now);
}

void Recorder::notice(JsonObjectConst p, uint32_t now) {
    if (!need(Read::Subscribe).done || !p["subscriptionId"].is<uint32_t>() || p["subscriptionId"] != subscription_) {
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
        machineTime(stamp, now);
        // Without notices a start of therapy could be seen too late for Wi-Fi.
        if (notices_) radio.power(p, now);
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
    machineTime(expectedMs_, now);
    heard_ = now;
    first_ = false;
    assembler_.onStreamData(p);
}

}  // namespace dock
