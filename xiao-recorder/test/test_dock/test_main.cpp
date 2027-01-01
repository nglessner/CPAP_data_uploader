#include <unity.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>
#include "dock_recorder.h"
#include "dock_gate.h"
#include "dock_setup.h"

using namespace dock;
using std::string;
using std::vector;

void setUp() {}
void tearDown() {}

static vector<Frame> wire;
static bool capture(const Frame& f) { wire.push_back(f); return true; }

// Independent wire decoder: do not use the production receive path as the
// oracle for the sender. The approved JSON below includes every parameter.
static void checkWire(const string& expected) {
    TEST_ASSERT_TRUE(wire.size() > 1);
    string body;
    uint32_t crc = 0;
    for (size_t i = 0; i < wire.size(); ++i) {
        const Frame& f = wire[i];
        TEST_ASSERT_FALSE(f.extended || f.remote);
        TEST_ASSERT_EQUAL_HEX32(0x383, f.id);
        bool last = i + 1 == wire.size();
        TEST_ASSERT_EQUAL(!i ? 1 : last ? 2 : 0, f.data[0]);
        TEST_ASSERT_TRUE(f.dlc <= 8 && f.dlc >= 2);
        if (!last) TEST_ASSERT_EQUAL(8, f.dlc);
        if (!i)
            for (int j = 4; j > 0; --j) crc = (crc << 8) | f.data[j];
        size_t from = i ? 1 : 5;
        body.append((const char*)f.data + from, f.dlc - from);
    }
    TEST_ASSERT_EQUAL(expected.size(), body.size());
    TEST_ASSERT_EQUAL_STRING(expected.c_str(), body.c_str());
    TEST_ASSERT_EQUAL_HEX32(as11::crc32((const uint8_t*)body.data(), body.size()), crc);
}

static void test_only_fixed_reads_can_leave() {
    for (uint32_t id : {1u, 42u, UINT32_MAX}) {
        string v1 = R"({"jsonrpc":"1.0","method":")";
        string n = R"(","id":)" + std::to_string(id);
        const string expected[] = {
            R"({"jsonrpc":"2.0","method":"GetVersion","id":)" + std::to_string(id) + "}",
            v1 + "GetDateTime" + n + "}",
            v1 + "Get" + n + R"(,"params":["FGState"]})",
            v1 + "SubscribeEvent" + n + R"(,"params":{"dataIds":["FGState","TherapyEvents-RespiratoryEvents","UsageEvents-TherapyStatusEvents"]}})",
            v1 + "StartStream" + n + R"(,"params":{"dataIds":["_RFL","_MKP","_MKF","_MKI","_MKE","_LKF","_RR2","_TD2","_MV2","_SNI","_FFL","_HRT","_SAO"],"sampleIntervalMs":40,"reportIntervalMs":200}})",
            v1 + "StartStream" + n + R"(,"params":{"dataIds":["_HCL","_HTL","_APC","_ATC","_PCS","_TCS","_CUR","_HPT"],"sampleIntervalMs":1000,"reportIntervalMs":1000}})",
            v1 + "Get" + n + R"(,"params":["SerialNumber"]})"
        };
        TEST_ASSERT_EQUAL(READS, sizeof expected / sizeof *expected);
        for (int i = 0; i < 256; ++i) {
            wire.clear();
            bool ok = sendRead(static_cast<Read>(i), id, capture);
            if (i < (int)READS) {
                TEST_ASSERT_TRUE(ok);
                checkWire(expected[i]);
            } else {
                TEST_ASSERT_FALSE(ok);
                TEST_ASSERT_TRUE(wire.empty());
            }
        }
    }
    TEST_ASSERT_FALSE(sendRead(Read::State, 0, capture));
    TEST_ASSERT_TRUE(wire.empty());
    TEST_ASSERT_FALSE(sendRead(Read::State, 1, [](const Frame& f) { capture(f); return false; }));
    TEST_ASSERT_EQUAL(1, wire.size());
}

// Synthetic peer. Not linked into the device image.
static vector<Frame> peer(const string& s) {
    vector<Frame> out;
    uint32_t crc = as11::crc32((const uint8_t*)s.data(), s.size());
    for (size_t pos = 0; pos < s.size();) {
        Frame f = {};
        f.id = 0x382;
        f.dlc = 1;
        if (s.size() <= 7) f.data[0] = 3;
        else if (!pos) {
            f.data[0] = 1;
            for (int i = 0; i < 4; ++i) f.data[f.dlc++] = crc >> (i * 8);
        } else if (s.size() - pos <= 7) f.data[0] = 2;
        while (f.dlc < 8 && pos < s.size()) f.data[f.dlc++] = s[pos++];
        out.push_back(f);
    }
    return out;
}

static void test_boundaries_damage_and_resync() {
    Drain rx;
    for (size_t n : {1, 7, 8, 10, 11, 4096, 4097}) {
        string body(n, 'q');
        for (auto& f : peer(body)) rx.receive(f, 0);
        if (n > 4096) { TEST_ASSERT_NULL(rx.front()); continue; }
        TEST_ASSERT_NOT_NULL(rx.front());
        TEST_ASSERT_EQUAL(n, rx.front()->size);
        TEST_ASSERT_EQUAL_MEMORY(body.data(), rx.front()->body, n);
        rx.pop();
    }
    auto parts = peer(string(15, 'z'));
    rx.receive(parts[0], UINT32_MAX - 80);
    rx.receive(parts[1], 200);
    rx.receive(parts[2], 210);
    TEST_ASSERT_NULL(rx.front());
    rx.receive(parts[0], 400);
    rx.lost();
    rx.receive(parts[2], 410);
    TEST_ASSERT_NULL(rx.front());
    parts[1].data[1] ^= 1;
    for (auto& f : parts) rx.receive(f, 500);
    TEST_ASSERT_EQUAL(1, rx.crcErrors);
    TEST_ASSERT_NULL(rx.front());
    Frame f = peer("one")[0];
    f.extended = true;
    rx.receive(f, 520);
    f.extended = false;
    f.remote = true;
    rx.receive(f, 520);
    f.remote = false;
    f.dlc = 9;
    rx.receive(f, 520);
    f.dlc = 0;
    rx.receive(f, 520);
    TEST_ASSERT_NULL(rx.front());
    rx.receive(peer("two")[0], 530);
    TEST_ASSERT_NOT_NULL(rx.front());
    TEST_ASSERT_EQUAL_MEMORY("two", rx.front()->body, 3);
}

static void test_startup_flood_and_bursts() {
    Drain rx;
    Frame boot = {0x2c8, 1, {}, false, false}, repeat = {0x796, 8, {}, false, false};
    rx.receive(boot, 0);
    for (unsigned i = 0; i < 7800 * 95; ++i) rx.receive(repeat, i * 10 / 78);
    TEST_ASSERT_TRUE(rx.sawBoot());
    TEST_ASSERT_EQUAL(741000, rx.repeats);
    TEST_ASSERT_EQUAL(0, rx.highWater);
    auto burst = peer(string(661, 'a'));
    TEST_ASSERT_EQUAL(95, burst.size());
    TEST_ASSERT_TRUE(5 * burst.size() <= RX_DEPTH);
    for (unsigned i = 0; i < 1000; ++i) {
        for (auto& f : burst) rx.receive(f, 95000 + i * 200);
        if (i % 5 == 4) {
            for (int j = 0; j < 5; ++j) {
                TEST_ASSERT_NOT_NULL(rx.front());
                TEST_ASSERT_EQUAL(661, rx.front()->size);
                rx.pop();
            }
        }
    }
    TEST_ASSERT_EQUAL(5, rx.highWater);
    TEST_ASSERT_FALSE(rx.overflow());
    for (size_t i = 0; i <= SLOTS; ++i) rx.receive(peer("xyz")[0], i);
    TEST_ASSERT_TRUE(rx.overflow());
    TEST_ASSERT_EQUAL(SLOTS, rx.highWater);
    TEST_ASSERT_EQUAL(0, rx.front()->at);
}

static const char* SERIAL = "TEST0000001";  // invented

struct Fake : Sink {
    vector<Read> calls;
    vector<as11::Bytes> blocks;
    vector<string> events;
    vector<string> marks;
    int ends = 0;
    bool fail = false;
    int revocations = 0, always = 0;
    void inhibitRadio(bool a) override { ++revocations; always += a; }
    Drain rx;
    Recorder rec{*this};
    bool request(Read op, uint32_t id) override {
        calls.push_back(op);
        return !fail && id == calls.size();
    }
    void event(const string& e) override { events.push_back(e); }
    void block(const as11::Bytes& b, uint64_t, bool) override { blocks.push_back(b); }
    void endSession() override { ++ends; }
    void mark(const char* why) override { marks.push_back(why); }
    void send(const string& s, uint32_t now) {
        for (auto& f : peer(s)) rx.receive(f, now);
        TEST_ASSERT_NOT_NULL(rx.front());
        rec.receive(*rx.front());
        rx.pop();
    }
    void reply(const string& json, uint32_t now) {
        send("{\"id\":" + std::to_string(calls.size()) + ",\"result\":" + json + "}", now);
    }
    void refuse(uint32_t now) {
        send("{\"id\":" + std::to_string(calls.size()) + R"(,"error":{"code":-1,"message":"no"}})", now);
    }
    int count(Read op) const { return std::count(calls.begin(), calls.end(), op); }
    void open(const string& state = "Therapy", const string& serial = SERIAL) {
        rec.begin(0);
        reply("{}", 1);
        reply(R"({"dateTime":"2028-02-01T01:02:00.000Z"})", 1);
        reply("{\"SerialNumber\":\"" + serial + "\"}", 2);
        reply(R"({"subscriptionId":9,"dataIds":[{"dataId":"FGState","valid":true},{"dataId":"TherapyEvents-RespiratoryEvents","valid":true},{"dataId":"UsageEvents-TherapyStatusEvents","valid":true}]})", 3);
        reply("{\"FGState\":\"" + state + "\"}", 4);
    }
    void stream(int id, uint32_t now) {
        reply("{\"streamId\":" + std::to_string(id) + R"(,"dataIds":[{"dataId":"_RFL","valid":true},{"dataId":"_MKP","valid":true}]})", now);
    }
    void samples(int id, uint32_t now, string ms) {
        send(R"({"method":"StreamData","params":{"streamId":)" + std::to_string(id) +
             R"(,"startTime":"2028-02-01T01:02:03.)" + ms +
             R"(Z","intervalMs":40,"data":[{"PatientFlow":[1,2,3,4,5]},{"MaskPressure":[5,4,3,2,1]}]}})", now);
    }
    void state(const string& value, uint32_t now) {
        send(R"({"method":"EventNotification","params":{"subscriptionId":9,"dataId":"FGState","events":[{"value":")" +
             value + R"("}]}})", now);
    }
};

static void test_therapy_blocks_events_and_stop() {
    Fake f;
    f.open();
    TEST_ASSERT_TRUE((f.calls == vector<Read>{Read::Version, Read::Clock, Read::Serial, Read::Subscribe, Read::State, Read::Stream}));
    f.stream(11, 10);
    f.samples(10, 15, "000");
    f.samples(11, 20, "000");
    f.samples(11, 220, "199");
    f.samples(11, 420, "402");
    f.samples(11, 620, "600");
    f.samples(11, 820, "800");
    TEST_ASSERT_EQUAL(1, f.blocks.size());
    TEST_ASSERT_EQUAL(0, f.rec.gaps);
    auto& block = f.blocks[0];
    TEST_ASSERT_EQUAL_MEMORY("CDS1", block.data(), 4);
    size_t at = 17 + strlen(SERIAL);
    TEST_ASSERT_EQUAL(strlen(SERIAL), block[16]);
    TEST_ASSERT_EQUAL_MEMORY(SERIAL, &block[17], strlen(SERIAL));
    TEST_ASSERT_EQUAL(25, block[at + 2]);
    TEST_ASSERT_EQUAL(1000, block[at + 4] + 256 * block[at + 5]);
    f.send(R"({"method":"EventNotification","params":{"subscriptionId":9,"dataId":"TherapyEvents-RespiratoryEvents","events":[{"event":"Mock","reportTime":"2028-02-01T01:02:04Z","durationSeconds":7}]}})", 830);
    TEST_ASSERT_EQUAL(1, f.events.size());
    TEST_ASSERT_TRUE(f.events[0].find("\"historical\":false") != string::npos);
    f.state("Standby", 900);
    TEST_ASSERT_FALSE(f.rec.streaming());
    TEST_ASSERT_EQUAL(1, f.ends);
    TEST_ASSERT_TRUE(f.calls.back() == Read::Power);
    f.samples(11, 940, "999");
    TEST_ASSERT_EQUAL(2, f.rec.stale);
}

static void test_backoff_is_immediate_then_capped() {
    TEST_ASSERT_EQUAL(0, Recorder::backoff(0));
    TEST_ASSERT_EQUAL(0, Recorder::backoff(1));
    TEST_ASSERT_EQUAL(250, Recorder::backoff(2));
    TEST_ASSERT_EQUAL(32000, Recorder::backoff(9));
    TEST_ASSERT_EQUAL(60000, Recorder::backoff(10));
    TEST_ASSERT_EQUAL(60000, Recorder::backoff(100000));
}

// A second recorder that keeps taking the stream: the dock keeps asking,
// ever more slowly, and never locks out.
static void test_stolen_stream_slows_down_and_never_stops() {
    Fake f;
    f.open();
    int asked = 0;
    uint32_t t = 10, quietest = 0, last = 0;
    for (; t < 3600000; t += 10) {
        f.rec.tick(t);
        if (f.count(Read::Stream) > asked && f.calls.back() == Read::Stream) {
            quietest = std::max(quietest, t - last);
            last = t;
            f.stream(100 + ++asked, t);
            f.samples(100 + asked, t, "000");
        } else if (f.calls.back() == Read::State) {
            f.send("{\"id\":" + std::to_string(f.calls.size()) + R"(,"result":{"FGState":"Therapy"}})", t);
        }
    }
    TEST_ASSERT_TRUE(f.rec.fault() == Fault::None);
    TEST_ASSERT_TRUE(quietest > 60000 && quietest < 61000);
    TEST_ASSERT_TRUE(asked > 60 && asked < 80);
    TEST_ASSERT_EQUAL(asked, f.blocks.size());  // each partial block was kept
    TEST_ASSERT_TRUE(f.rec.stalls >= 60);
    TEST_ASSERT_EQUAL(0, f.ends);
}

static void test_one_stall_costs_no_time_and_a_late_reply_is_ignored() {
    Fake f;
    f.open();
    f.stream(10, 10);
    f.samples(10, 20, "000");
    f.rec.tick(619);
    TEST_ASSERT_TRUE(f.rec.streaming());
    f.rec.tick(620);
    TEST_ASSERT_FALSE(f.rec.streaming());
    TEST_ASSERT_TRUE(f.calls.back() == Read::Stream);
    TEST_ASSERT_EQUAL(1, f.blocks.size());
    TEST_ASSERT_TRUE((f.marks == vector<string>{"trouble"}));

    Fake g;
    g.open();
    size_t id = g.calls.size();
    g.state("Standby", 7);
    g.send("{\"id\":" + std::to_string(id) + R"(,"result":{"streamId":100}})", 10);
    TEST_ASSERT_FALSE(g.rec.streaming());
    TEST_ASSERT_EQUAL(1, g.rec.stale);
    TEST_ASSERT_TRUE(g.rec.fault() == Fault::None);
}

// The defect this replaces: one lost reply in about 14,000 ended the night.
static void test_a_night_survives_lost_and_refused_replies() {
    Fake f;
    f.open();
    f.stream(7, 5);
    uint64_t ms = 0;
    unsigned lost = 0, seen = f.calls.size();
    for (uint32_t t = 200; t < 8u * 3600000; t += 200, ms += 200) {
        char iso[32];
        snprintf(iso, sizeof iso, "2028-02-01T%02u:%02u:%02u.%03uZ", unsigned(ms / 3600000),
                 unsigned(ms / 60000 % 60), unsigned(ms / 1000 % 60), unsigned(ms % 1000));
        f.send(R"({"method":"StreamData","params":{"streamId":7,"startTime":")" + string(iso) +
               R"(","intervalMs":40,"data":[{"PatientFlow":[1,2,3,4,5]},{"MaskPressure":[5,4,3,2,1]}]}})", t);
        f.rec.tick(t);
        if (f.calls.size() == seen) continue;
        seen = f.calls.size();
        TEST_ASSERT_TRUE(f.calls.back() == Read::State);
        if (++lost % 10 == 0) continue;                       // no answer
        if (lost % 10 == 5) f.refuse(t);
        else f.reply(R"({"FGState":"Therapy"})", t);
    }
    TEST_ASSERT_TRUE(f.rec.fault() == Fault::None);
    TEST_ASSERT_TRUE(f.rec.streaming());
    TEST_ASSERT_EQUAL(0, f.rec.gaps);
    TEST_ASSERT_EQUAL(0, f.ends);
    TEST_ASSERT_EQUAL(1, f.count(Read::Stream));
    TEST_ASSERT_EQUAL(8 * 3600 - 1, f.blocks.size());
    TEST_ASSERT_TRUE(f.rec.timeouts > 200 && f.rec.refused > 200);
    TEST_ASSERT_TRUE(f.marks.size() >= 10 && f.marks.size() < 20);  // then hourly
}

static void test_a_refused_stream_is_asked_for_again() {
    Fake f;
    f.open();
    f.refuse(5);
    TEST_ASSERT_TRUE(f.calls.back() == Read::Stream);
    f.reply(R"({"streamId":0,"dataIds":[]})", 6);  // no flow or pressure
    TEST_ASSERT_EQUAL(2, f.rec.refused);
    int before = f.count(Read::Stream);
    f.rec.tick(255);
    TEST_ASSERT_EQUAL(before, f.count(Read::Stream));
    f.rec.tick(256);
    TEST_ASSERT_EQUAL(before + 1, f.count(Read::Stream));
    f.stream(4, 260);
    TEST_ASSERT_TRUE(f.rec.streaming());
}

static void test_a_bad_state_reply_does_not_end_the_session() {
    for (const char* body : {R"({"FGState":null})", R"({"Other":1})", R"("text")"}) {
        Fake f;
        f.open();
        f.stream(3, 5);
        f.samples(3, 6, "000");
        f.rec.tick(10004);
        f.samples(3, 9900, "200");
        f.rec.tick(10004);
        TEST_ASSERT_TRUE(f.calls.back() == Read::Stream || f.calls.back() == Read::State);
        if (f.calls.back() != Read::State) { f.stream(3, 10005); f.samples(3, 20000, "400"); f.rec.tick(20005); }
        f.reply(body, 20006);
        TEST_ASSERT_TRUE(f.rec.state() == State::Therapy);
        TEST_ASSERT_EQUAL(0, f.ends);
    }
}

// The receiver stamps a reply just before the tick that sets a wait.
static void test_a_reply_older_than_the_last_tick_does_not_skip_a_wait() {
    Fake f;
    f.open();
    f.stream(10, 10);
    f.samples(10, 20, "000");
    f.rec.tick(620);
    f.stream(11, 630);
    uint32_t t = 630;
    for (; f.count(Read::State) < 2; f.rec.tick(t += 200)) {
        char start[40];
        snprintf(start, sizeof start, "2028-02-01T01:02:%02u.%03uZ", unsigned(t / 1000), unsigned(t % 1000));
        f.send(string(R"({"method":"StreamData","params":{"streamId":11,"startTime":")") + start +
               R"(","intervalMs":40,"data":[{"PatientFlow":[1,2,3,4,5]},{"MaskPressure":[5,4,3,2,1]}]}})", t);
        TEST_ASSERT_TRUE(t < 12000);
    }
    TEST_ASSERT_TRUE(f.rec.streaming());
    while (f.rec.streaming()) f.rec.tick(++t);
    int asked = f.count(Read::Stream);
    f.reply(R"({"FGState":"Therapy"})", t - 1);
    TEST_ASSERT_EQUAL(asked, f.count(Read::Stream));
    f.rec.tick(t + 249);
    TEST_ASSERT_EQUAL(asked, f.count(Read::Stream));
    f.rec.tick(t + 250);
    TEST_ASSERT_EQUAL(asked + 1, f.count(Read::Stream));
}

// Wi-Fi needs proof of standby that is never three seconds old.
static void test_unanswered_questions_do_not_delay_the_state_poll() {
    Fake f;
    f.rec.begin(0);
    size_t seen = 0;
    uint32_t asked = 0, last = 0, longest = 0;
    for (uint32_t t = 1; t < 1800000; ++t) {
        f.rec.tick(t);
        if (f.calls.size() != seen) {
            seen = f.calls.size();
            asked = t;
            if (f.calls.back() == Read::State) {
                if (last > 60000) longest = std::max(longest, t - last);
                last = t;
            }
        }
        if (t != asked + 12) continue;
        if (f.calls.back() == Read::State) f.reply(R"({"FGState":"Standby"})", t);
        else if (f.calls.back() != Read::Serial && f.calls.back() != Read::Subscribe) f.refuse(t);
    }
    TEST_ASSERT_TRUE(f.count(Read::Serial) > 20 && f.count(Read::Subscribe) > 20);
    TEST_ASSERT_TRUE(longest >= 2000 && longest <= 2501);
}

static void test_records_without_a_serial_and_never_mixes_one() {
    Fake f;
    f.rec.begin(0);
    f.reply("{}", 1);
    f.reply("{}", 1);
    uint32_t t = 1;
    while (f.calls.back() == Read::Serial || f.calls.back() == Read::Clock) {
        if (f.calls.back() == Read::Serial && f.rec.refused < 3) f.reply(R"({"SerialNumber":"bad serial!"})", t);
        f.rec.tick(t += 50);
        TEST_ASSERT_TRUE(t < 5000);
    }
    TEST_ASSERT_EQUAL(3, f.count(Read::Serial));
    TEST_ASSERT_TRUE(f.calls.back() == Read::Subscribe);
    f.reply(R"({"subscriptionId":9,"dataIds":[]})", t);
    f.reply(R"({"FGState":"Therapy"})", t);
    TEST_ASSERT_TRUE(f.calls.back() == Read::Stream);
    f.stream(1, t);
    for (int i = 0; i < 5; ++i) f.samples(1, t + i * 200, std::to_string(i * 2) + "00");
    TEST_ASSERT_EQUAL(1, f.blocks.size());
    TEST_ASSERT_EQUAL(0, f.blocks[0][16]);
    t += 900;
    f.state("Standby", t);
    TEST_ASSERT_EQUAL(3, f.count(Read::Serial));
    while (f.calls.back() != Read::Serial) {
        if (f.calls.back() == Read::Power) f.refuse(t);
        else if (f.calls.back() == Read::State) f.reply(R"({"FGState":"Standby"})", t);
        f.rec.tick(t += 50);
        TEST_ASSERT_TRUE(t < 60000);
    }
    f.reply("{\"SerialNumber\":\"" + string(SERIAL) + "\"}", t);
    f.state("Therapy", t + 10);
    while (!f.rec.streaming()) {
        if (f.calls.back() == Read::Stream) f.stream(2, t);
        else if (f.calls.back() == Read::State) f.reply(R"({"FGState":"Therapy"})", t);
        else f.refuse(t);
    }
    f.samples(2, t + 20, "000");
    f.state("Standby", t + 30);
    TEST_ASSERT_EQUAL_MEMORY(SERIAL, &f.blocks.back()[17], strlen(SERIAL));
}

static void test_status_names_no_machine() {
    Fake f;
    f.open();
    f.rec.stop();
    JsonDocument d;
    f.rec.describe(d.to<JsonObject>(), 5001);
    string out;
    serializeJson(d, out);
    TEST_ASSERT_TRUE(out.find(SERIAL) == string::npos);
    TEST_ASSERT_TRUE(d["identified"] == true);
    TEST_ASSERT_TRUE(d["fault"] == "transport");
    TEST_ASSERT_TRUE(d["machineMs"] == as11::isoToMs("2028-02-01T01:02:05.000Z"));
    TEST_ASSERT_TRUE((f.marks == vector<string>{"session", "lockout"}));
}


static void test_silent_peer_is_asked_less_and_less() {
    Fake f;
    f.rec.begin(UINT32_MAX - 99);
    f.send(R"({"method":"Other","params":{"method":"Unknown"}})", 20);
    f.send(R"({"id":55,"result":{"FGState":"Therapy"}})", 21);
    f.send("{broken", 22);
    TEST_ASSERT_EQUAL(1, f.calls.size());
    for (uint32_t t = 30; t < 3600000; t += 10) f.rec.tick(t);
    TEST_ASSERT_TRUE(f.rec.fault() == Fault::None);
    size_t hour = f.calls.size();
    TEST_ASSERT_TRUE(hour < 250);
    for (uint32_t t = 3600000; t < 3660000; t += 10) f.rec.tick(t);
    TEST_ASSERT_TRUE(f.calls.size() - hour <= 3);  // state, notices and serial
    f.send("{\"id\":" + std::to_string(f.calls.size()) + R"(,"result":{"FGState":"Therapy","subscriptionId":1,"SerialNumber":"X"}})", 3660000);
    Fake g;
    g.fail = true;
    g.rec.begin(0);
    TEST_ASSERT_TRUE(g.rec.fault() == Fault::Send);
    TEST_ASSERT_TRUE((g.marks == vector<string>{"lockout"}));
    g.rec.tick(600000);
    TEST_ASSERT_EQUAL(1, g.calls.size());
}

static const char* POWER = R"({"intervalMs":1000,"data":[{"HumidifierPlateCurrent":[12]},{"HeatedTubeCurrent":[9]},{"MotorCurrent":[4]},{"_APC":[0]},{"_ATC":[0]},{"_PCS":[0]},{"_TCS":[0]},{"HumidifierPlateTemperature":[28.5]}]})";

static void test_radio_requires_continuous_evidence() {
    RadioPolicy p;
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, POWER));
    TEST_ASSERT_FALSE(p.allow(0));
    for (uint32_t t = 0; t <= 900000; t += 20) {
        if (!(t % 2000)) p.state(State::Standby, t);
        if (!(t % 1000)) p.power(d.as<JsonObjectConst>(), t);
        p.voltage(true, t);
        if (t < 60000 && p.allow(t)) TEST_FAIL_MESSAGE("joined early");
        if (t < 900000 && p.upload(t)) TEST_FAIL_MESSAGE("uploaded early");
    }
    TEST_ASSERT_TRUE(p.upload(900000));
    RadioPolicy copy = p;
    copy.voltage(false, 900020);
    TEST_ASSERT_FALSE(copy.allow(900020));
    copy.voltage(true, 900040);
    TEST_ASSERT_FALSE(copy.allow(900040));
    copy = p;
    copy.state(State::Therapy, 900001);
    TEST_ASSERT_FALSE(copy.allow(900001));
    copy = p;
    copy.state(State::Unknown, 900001);
    TEST_ASSERT_FALSE(copy.allow(900001));
    TEST_ASSERT_FALSE(p.allow(900101));
    copy = p;
    for (uint32_t t = 900020; t < 901600; t += 20) copy.voltage(true, t);
    TEST_ASSERT_FALSE(copy.allow(901600));
    for (int i = 0; i < 8; ++i) {
        JsonDocument bad = d;
        bad["data"][i].clear();
        copy = p;
        copy.power(bad.as<JsonObjectConst>(), 900010);
        TEST_ASSERT_FALSE(copy.allow(900010));
    }
    d["data"][5]["_PCS"][0] = 1;
    p.power(d.as<JsonObjectConst>(), 900010);
    TEST_ASSERT_FALSE(p.allow(900010));
}

static void powerStream(Fake& f) {
    f.reply(R"({"streamId":2,"dataIds":[{"dataId":"_HCL","valid":true},{"dataId":"_HTL","valid":true},{"dataId":"_APC","valid":true},{"dataId":"_ATC","valid":true},{"dataId":"_PCS","valid":true},{"dataId":"_TCS","valid":true},{"dataId":"_CUR","valid":true},{"dataId":"_HPT","valid":true}]})", 5);
}

static void test_end_to_end_power_and_lost_evidence() {
    Fake f;
    f.open("Standby");
    powerStream(f);
    string power;
    for (uint32_t t = 0; t <= 61000; t += 20) {
        uint32_t now = t + 10;
        f.rec.tick(now);
        if (t && t % 2000 == 0) f.reply(R"({"FGState":"Standby"})", now);
        if (t % 1000 == 0) {
            char iso[32];
            snprintf(iso, sizeof iso, "2029-05-03T04:%02u:%02u.000Z", t / 60000, (t / 1000) % 60);
            power = R"({"method":"StreamData","params":{"streamId":2,"startTime":")" +
                    string(iso) + R"(",)" + (POWER + 1) + "}";
            f.send(power, now);
        }
        f.rec.radio.voltage(true, now);
    }
    TEST_ASSERT_TRUE(f.rec.fault() == Fault::None);
    TEST_ASSERT_TRUE(f.rec.radio.allow(61010));
    TEST_ASSERT_FALSE(f.rec.radio.upload(61010));
    f.send(power, 61015);  // replayed timestamp cannot refresh permission
    TEST_ASSERT_FALSE(f.rec.radio.allow(61015));
    f.state("Therapy", 61020);
    TEST_ASSERT_TRUE(f.calls.back() == Read::Stream);
    TEST_ASSERT_FALSE(f.rec.radio.allow(61020));
}

static void test_standby_to_therapy_preempts_power() {
    Fake f;
    f.open("Standby");
    TEST_ASSERT_TRUE(f.calls.back() == Read::Power);
    powerStream(f);
    f.rec.tick(2010);
    TEST_ASSERT_TRUE(f.calls.back() == Read::State);
    f.state("Therapy", 2011);
    TEST_ASSERT_EQUAL(1, f.revocations);
    f.reply(R"({"FGState":"Standby"})", 2012);
    f.rec.tick(2013);
    TEST_ASSERT_TRUE(f.calls.back() == Read::Stream);
    f.stream(3, 2014);
    TEST_ASSERT_TRUE(f.rec.streaming());
    f.send(R"({"method":"EventNotification","params":{"subscriptionId":9,"dataId":"UsageEvents-TherapyStatusEvents","events":[{"event":"TherapyStop"}]}})", 2100);
    TEST_ASSERT_FALSE(f.rec.streaming());
    TEST_ASSERT_FALSE(f.rec.radio.allow(2100));
}

static void test_only_a_new_start_of_therapy_ends_a_fault_report() {
    Fake f;
    f.open("Standby");
    f.state("Therapy", 2000);
    TEST_ASSERT_EQUAL(1, f.always);
    f.state("Therapy", 2015);  // not a new start, so a fault report may go on
    f.state("Ramp", 2016);
    TEST_ASSERT_EQUAL(3, f.revocations);
    TEST_ASSERT_EQUAL(1, f.always);
    f.state("Therapy", 2017);
    TEST_ASSERT_EQUAL(2, f.always);
    f.rec.stop();
    TEST_ASSERT_EQUAL(3, f.always);
}

static void test_dominant_line_requires_no_intervening_edges() {
    DominantMonitor m;
    TEST_ASSERT_FALSE(m.stuck(true, 0, 0));
    TEST_ASSERT_FALSE(m.stuck(true, 25, 2000));
    TEST_ASSERT_FALSE(m.stuck(false, 25, 4000));
    TEST_ASSERT_FALSE(m.stuck(true, 25, 6000));
    TEST_ASSERT_FALSE(m.stuck(true, 25, 6999));
    TEST_ASSERT_TRUE(m.stuck(true, 25, 7000));
}

static void test_button_tap_and_bounce() {
    Button b;
    TEST_ASSERT_TRUE(b.update(true, 3000) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3010) == Press::None);
    TEST_ASSERT_TRUE(b.update(true, 3020) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3030) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3100) == Press::None);
    TEST_ASSERT_TRUE(b.update(true, 3200) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3240) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3340) == Press::None);
    TEST_ASSERT_TRUE(b.update(true, 3400) == Press::None);
    TEST_ASSERT_TRUE(b.update(true, 3450) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3460) == Press::None);
    TEST_ASSERT_TRUE(b.update(true, 3470) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3480) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3529) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3530) == Press::Setup);
    TEST_ASSERT_TRUE(b.update(false, 3580) == Press::None);
}

static void test_setup_window() {
    TEST_ASSERT_EQUAL_UINT32(0, setupTap(0, false, 500));
    TEST_ASSERT_FALSE(setupOpen(0, true, 600));
    uint32_t request = setupTap(0, true, UINT32_MAX - 999);
    TEST_ASSERT_TRUE(setupOpen(request, true, 178999));
    TEST_ASSERT_FALSE(setupOpen(request, true, 179000));
    TEST_ASSERT_FALSE(setupOpen(request, false, 1000));
    TEST_ASSERT_EQUAL_UINT32(0, setupTap(request, true, 1000));
    TEST_ASSERT_TRUE(setupOpen(setupTap(0, true, 0), true, 1));
}

static void test_setup_only_accepts_network_credentials() {
    Network n{};
    TEST_ASSERT_FALSE(n.valid());
    auto parse = [&](string body) { return parseNetwork(body.c_str(), body.size(), n); };
    TEST_ASSERT_TRUE(parse(R"({"ssid":"test & lab","password":"any 8+ chars"})"));
    TEST_ASSERT_TRUE(n.valid());
    TEST_ASSERT_EQUAL_STRING("test & lab", n.ssid);
    TEST_ASSERT_EQUAL_STRING("any 8+ chars", n.password);
    TEST_ASSERT_FALSE(parse(R"({"ssid":"","password":"12345678"})"));
    TEST_ASSERT_FALSE(parse(R"({"ssid":12,"password":"12345678"})"));
    TEST_ASSERT_FALSE(parse(R"({"ssid":"ab\u0000cd","password":"12345678"})"));
    TEST_ASSERT_FALSE(parse(R"({"ssid":"lab","password":"1234567"})"));
    TEST_ASSERT_FALSE(parse(R"({"ssid":"lab","password":"12345678","method":"StartStream"})"));
    auto body = [](int a, int b) {
        return "{\"ssid\":\"" + string(a, 'n') + "\",\"password\":\"" + string(b, 'p') + "\"}";
    };
    TEST_ASSERT_TRUE(parse(body(32, 63)));
    TEST_ASSERT_TRUE(n.valid());
    TEST_ASSERT_FALSE(parse(body(33, 63)));
    TEST_ASSERT_FALSE(parse(body(32, 64)));
    TEST_ASSERT_FALSE(parse(string(640, ' ') + body(32, 63)));
    memset(n.password, 'q', sizeof n.password);
    TEST_ASSERT_FALSE(n.valid());
}

static void test_travel_requires_hold_and_stopped_silent_bus() {
    TravelSetup early;
    early.stopped(BusExit::Silent, true, false);
    TEST_ASSERT_TRUE(early.request(Press::None, true));
    TEST_ASSERT_FALSE(early.request(Press::None, true));
    TEST_ASSERT_FALSE(early.request(Press::Setup, true));
    TEST_ASSERT_TRUE(early.request(Press::Hold, true));

    TravelSetup late;
    late.stopped(BusExit::FirstProbeFailed, false, true);
    TEST_ASSERT_TRUE(late.eligible());
    TEST_ASSERT_FALSE(late.request(Press::None, true));
    TEST_ASSERT_FALSE(late.request(Press::Setup, true));
    TEST_ASSERT_TRUE(late.request(Press::Hold, true));
    TEST_ASSERT_FALSE(late.request(Press::Hold, false));
    TEST_ASSERT_FALSE(late.request(Press::Hold, true));

    for (BusExit reason : {BusExit::Silent, BusExit::FirstProbeFailed, BusExit::Fault}) {
        TravelSetup other;
        other.stopped(reason, false, false);
        TEST_ASSERT_FALSE(other.request(Press::Hold, true));
    }
    TravelSetup fault;
    fault.stopped(BusExit::Fault, true, true);
    TEST_ASSERT_FALSE(fault.request(Press::Hold, true));
}

static void test_travel_disqualified_by_any_peer_or_edge() {
    Qualification q;
    TEST_ASSERT_FALSE(q.silent());
    q.start(0, 0, false);
    TEST_ASSERT_TRUE(q.silent());
    q.observe(3, 1, false, false, nullptr);
    TEST_ASSERT_FALSE(q.silent());
    Qualification peer;
    Frame startup = {0x796, 8, {}, false, false};
    peer.start(0, 0, false);
    peer.observe(20, 0, false, false, &startup);
    TEST_ASSERT_FALSE(peer.silent());
    Qualification late;
    late.start(0, 0, false);
    TEST_ASSERT_TRUE(late.observe(60000, 0, false, false, nullptr));
    TEST_ASSERT_TRUE(late.silent());
}

static void test_five_networks_update_forget_and_restore() {
    Networks saved{};
    Network home{"home", "home-only"};
    TEST_ASSERT_TRUE(saved.restore(&home, sizeof home));
    TEST_ASSERT_TRUE(saved.save({"office", "example1"}));
    TEST_ASSERT_TRUE(saved.save({"cabin", "example2"}));
    TEST_ASSERT_TRUE(saved.save({"guest", "example3"}));
    TEST_ASSERT_TRUE(saved.save({"trip", "example4"}));
    TEST_ASSERT_FALSE(saved.save({"six", "example5"}));
    TEST_ASSERT_EQUAL_UINT8(5, saved.count);
    TEST_ASSERT_EQUAL_STRING("home", saved.list[4].ssid);
    TEST_ASSERT_TRUE(saved.save({"home", "changed-password"}));
    TEST_ASSERT_EQUAL_UINT8(5, saved.count);
    TEST_ASSERT_EQUAL_STRING("home", saved.list[0].ssid);
    TEST_ASSERT_EQUAL_STRING("changed-password", saved.list[0].password);
    TEST_ASSERT_EQUAL_STRING("trip", saved.list[1].ssid);
    TEST_ASSERT_FALSE(saved.forget("unknown"));
    TEST_ASSERT_TRUE(saved.forget("cabin"));
    TEST_ASSERT_EQUAL_UINT8(4, saved.count);
    TEST_ASSERT_EQUAL(0, saved.list[4].password[0]);
    TEST_ASSERT_TRUE(saved.save({"six", "example5"}));
    Networks reloaded{};
    TEST_ASSERT_TRUE(reloaded.restore(&saved, sizeof saved));
    TEST_ASSERT_EQUAL_MEMORY(&saved, &reloaded, sizeof saved);
    saved.list[1] = saved.list[0];
    TEST_ASSERT_FALSE(reloaded.restore(&saved, sizeof saved));
    TEST_ASSERT_EQUAL_UINT8(0, reloaded.count);
    saved.count = 255;
    TEST_ASSERT_FALSE(reloaded.restore(&saved, sizeof saved));
    TEST_ASSERT_FALSE(reloaded.restore(&saved, sizeof saved - 1));
    TEST_ASSERT_EQUAL_UINT8(0, reloaded.count);
}

static void test_join_order_and_no_station_in_travel_mode() {
    Networks saved{};
    JoinOrder order;
    const Network* n = nullptr;
    TEST_ASSERT_FALSE(order.take(saved, "", false, 0, n));
    TEST_ASSERT_TRUE(saved.save({"home", "home-only"}));
    TEST_ASSERT_TRUE(saved.save({"trip", "trip-only"}));
    TEST_ASSERT_FALSE(order.take(saved, "fallback", true, 0, n));
    TEST_ASSERT_TRUE(order.take(saved, "fallback", false, UINT32_MAX - 99, n));
    TEST_ASSERT_EQUAL_STRING("trip", n->ssid);
    TEST_ASSERT_FALSE(order.take(saved, "fallback", false, 899, n));
    TEST_ASSERT_TRUE(order.take(saved, "fallback", false, 900, n));
    TEST_ASSERT_EQUAL_STRING("home", n->ssid);
    TEST_ASSERT_TRUE(order.take(saved, "fallback", false, 1900, n));
    TEST_ASSERT_NULL(n);
    TEST_ASSERT_FALSE(order.take(saved, "fallback", false, 31899, n));
    TEST_ASSERT_FALSE(order.take(saved, "fallback", true, 31900, n));
    TEST_ASSERT_TRUE(order.take(saved, "home", false, 31900, n));
    TEST_ASSERT_EQUAL_STRING("trip", n->ssid);
    TEST_ASSERT_TRUE(order.take(saved, "home", false, 32900, n));
    TEST_ASSERT_EQUAL_STRING("home-only", n->password);
    TEST_ASSERT_FALSE(order.take(saved, "home", false, 33900, n));
    TEST_ASSERT_TRUE(order.take(saved, "home", false, 62900, n));
    TEST_ASSERT_EQUAL_STRING("trip", n->ssid);
}

static void test_local_stop_and_restart() {
    Button b;
    TEST_ASSERT_TRUE(b.update(false, 0) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 50) == Press::None);
    TEST_ASSERT_TRUE(b.update(true, UINT32_MAX - 999) == Press::None);
    TEST_ASSERT_TRUE(b.update(true, 999) == Press::None);
    TEST_ASSERT_TRUE(b.update(true, 1000) == Press::Hold);
    TEST_ASSERT_TRUE(b.update(true, 3000) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3100) == Press::None);
    TEST_ASSERT_TRUE(b.update(false, 3150) == Press::None);
    RestartPolicy soft(false), cold(true);
    TEST_ASSERT_FALSE(soft.canQualify());
    TEST_ASSERT_TRUE(cold.canQualify());
    cold.trip();
    TEST_ASSERT_FALSE(cold.canQualify());
}

static void test_quiet_requires_clean_window_after_wake() {
    Qualification q;
    Frame wake = {0x2c8, 1, {}, false, false};
    // Standby indications cannot qualify or start the timer.
    TEST_ASSERT_FALSE(q.observe(5000, 1, true, false, &wake));
    TEST_ASSERT_FALSE(q.discoveryReady(16000, true));
    q.start(UINT32_MAX - 999, 12, false);
    TEST_ASSERT_FALSE(q.observe(58999, 12, false, false, nullptr));
    TEST_ASSERT_TRUE(q.observe(59000, 12, false, false, nullptr));
    TEST_ASSERT_TRUE(q.discoveryReady(0, false));
}

// An AirSense that is starting with nobody acknowledging: glitches, error
// flags, then its own frames. None of it may end the night.
static void test_noise_only_starts_the_wait_again() {
    for (int i = 0; i < 9; ++i) {
        Qualification q;
        q.start(0, 0, false);
        Frame f = {0x796, 8, {}, i == 3, i == 4};
        if (i == 5) f.id = 0x383;  // someone else is asking
        if (i == 6) f.dlc = 9;
        if (i == 7) f.dlc = 0;
        if (i == 8) f.id = 0x100;
        TEST_ASSERT_FALSE(q.observe(50000, i == 0 ? 7 : 0, i == 1, i == 2, i > 2 ? &f : nullptr));
        TEST_ASSERT_FALSE(q.discoveryReady(20000, true));
        TEST_ASSERT_FALSE(q.observe(109999, i == 0 ? 7 : 0, false, false, nullptr));
        TEST_ASSERT_FALSE(q.silent());
        TEST_ASSERT_TRUE(q.observe(110000, i == 0 ? 7 : 0, false, false, nullptr));
    }
}

static void test_startup_ack_precedes_discovery() {
    Frame f = {0x796, 8, {}, false, false};
    Qualification log;
    log.start(0, 0, false);
    TEST_ASSERT_TRUE(log.observe(10, 23, false, true, &f));  // errors before it are normal
    TEST_ASSERT_FALSE(log.discoveryReady(14999, false));
    TEST_ASSERT_TRUE(log.discoveryReady(15000, false));
    TEST_ASSERT_TRUE(log.discoveryReady(1, true));
    for (uint32_t id : {0x2c8u, 0x382u}) {  // start notice, or a stream from before a restart
        Qualification q;
        q.start(0, 0, false);
        f.id = id;
        TEST_ASSERT_TRUE(q.observe(1, 5, false, false, &f));
        TEST_ASSERT_TRUE(q.discoveryReady(0, false));
    }
}

static bool feed(Supply& s, std::initializer_list<uint32_t> values, int times = 1) {
    bool ok = false;
    while (times--) for (uint32_t v : values) ok = s.add(v);
    return ok;
}

static void test_supply_allows_the_boards_own_load() {
    // 24.15 V reads 239 mV idle. With Wi-Fi, 0.12 A in R1 makes it 233.6 mV,
    // and 1 % resistors move both by up to 4.7 mV.
    for (int error : {-5, 0, 5}) {
        Supply s(210);
        uint32_t idle = 239 + error;
        TEST_ASSERT_FALSE(s.ready());
        TEST_ASSERT_TRUE(feed(s, {idle, idle + 1, idle}, 5));
        TEST_ASSERT_TRUE(s.ready());
        TEST_ASSERT_TRUE(feed(s, {idle - 6}, 20));
        TEST_ASSERT_TRUE(feed(s, {idle - 6, 0, idle - 6}, 5));  // lone bad readings
        TEST_ASSERT_TRUE(feed(s, {idle - 16}, 3));
        TEST_ASSERT_FALSE(feed(s, {idle - 17}, 3));             // 1.7 V down
        TEST_ASSERT_TRUE(feed(s, {idle}, 3));
        TEST_ASSERT_FALSE(feed(s, {271}, 3));
    }
    Supply measured(230);  // this board's own floor decides first
    TEST_ASSERT_TRUE(feed(measured, {239}, 12));
    TEST_ASSERT_TRUE(feed(measured, {230}, 3));
    TEST_ASSERT_FALSE(feed(measured, {229}, 3));
    Supply low(230);
    feed(low, {229}, 200);
    TEST_ASSERT_FALSE(low.ready());
}

static void test_supply_needs_a_steady_plausible_start() {
    Supply off(210), high(210), moving(210);
    feed(off, {0}, 200);
    feed(high, {280}, 200);
    for (uint32_t i = 0; i < 200; ++i) moving.add(215 + (i / 3 % 2) * 20);
    TEST_ASSERT_FALSE(off.ready() || high.ready() || moving.ready());
    feed(moving, {238}, 12);
    TEST_ASSERT_EQUAL(238, moving.baseline());
}

static void test_fault_reports_stay_few() {
    using Kind = FaultReport::Kind;
    uint32_t kept = 0;
    FaultReport f(kept);
    uint32_t now = 0;
    // One pass a second. How often a try started.
    auto hours = [&](double h, bool present, bool works) {
        int tries = 0;
        for (uint32_t end = now + h * 3600000; now < end; now += 1000) {
            f.lasting(Kind::Card, present, now);
            bool was = f.trying();
            if (f.update(true, true, now) && !was) ++tries;
            if (f.trying() && works) f.sent();
        }
        return tries;
    };
    TEST_ASSERT_EQUAL(1, hours(11.9, true, true));   // once for trouble that goes on
    TEST_ASSERT_EQUAL(0, kept);                      // that says nothing about resets
    TEST_ASSERT_EQUAL(1, hours(6, true, true));      // and again half a day later
    TEST_ASSERT_EQUAL(0, hours(0.5, false, true));
    TEST_ASSERT_EQUAL(0, hours(2, true, true));      // not each time it comes back
    TEST_ASSERT_EQUAL(3, hours(15, true, false));
    TEST_ASSERT_TRUE(f.gaveUp());
    TEST_ASSERT_EQUAL(0, kept);
    f.stopped();
    TEST_ASSERT_FALSE(f.gaveUp());
    TEST_ASSERT_EQUAL(3, hours(5, false, false));
    TEST_ASSERT_TRUE(f.gaveUp() && f.due(Kind::Stop));
    TEST_ASSERT_EQUAL(3, kept);

    // Cut off by a reset in the middle of a card report, and again after that.
    kept = 0;
    FaultReport first(kept);
    for (now = 0; !first.trying(); now += 1000) {
        first.lasting(Kind::Card, true, now);
        first.update(true, true, now);
    }
    TEST_ASSERT_EQUAL(1, kept);
    for (uint32_t used = 1; used <= 3; ++used) {
        FaultReport next(kept);
        next.stopped();
        bool tried = false;
        for (now = 0; now < 600000 && !tried; now += 1000) tried = next.update(true, true, now);
        TEST_ASSERT_EQUAL(used < 3, tried);
    }
    kept = 0xdeadbeef;  // memory that did not survive
    FaultReport garbage(kept);
    garbage.stopped();
    for (now = 0; now < 7200000; now += 1000) TEST_ASSERT_FALSE(garbage.update(true, true, now));
}

static void test_fault_types() {
    for (auto gate : {"bus-off", "bus-errors", "stuck-dominant", "send-failed"})
        TEST_ASSERT_EQUAL_STRING("bus", faultType(gate));
    TEST_ASSERT_EQUAL_STRING("supply", faultType("supply"));
    for (auto gate : {"reset", "receive-loss", "radio"}) TEST_ASSERT_EQUAL_STRING("dock", faultType(gate));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_only_fixed_reads_can_leave);
    RUN_TEST(test_boundaries_damage_and_resync);
    RUN_TEST(test_startup_flood_and_bursts);
    RUN_TEST(test_therapy_blocks_events_and_stop);
    RUN_TEST(test_backoff_is_immediate_then_capped);
    RUN_TEST(test_stolen_stream_slows_down_and_never_stops);
    RUN_TEST(test_one_stall_costs_no_time_and_a_late_reply_is_ignored);
    RUN_TEST(test_a_night_survives_lost_and_refused_replies);
    RUN_TEST(test_a_refused_stream_is_asked_for_again);
    RUN_TEST(test_a_bad_state_reply_does_not_end_the_session);
    RUN_TEST(test_a_reply_older_than_the_last_tick_does_not_skip_a_wait);
    RUN_TEST(test_unanswered_questions_do_not_delay_the_state_poll);
    RUN_TEST(test_records_without_a_serial_and_never_mixes_one);
    RUN_TEST(test_status_names_no_machine);
    RUN_TEST(test_silent_peer_is_asked_less_and_less);
    RUN_TEST(test_radio_requires_continuous_evidence);
    RUN_TEST(test_end_to_end_power_and_lost_evidence);
    RUN_TEST(test_standby_to_therapy_preempts_power);
    RUN_TEST(test_only_a_new_start_of_therapy_ends_a_fault_report);
    RUN_TEST(test_dominant_line_requires_no_intervening_edges);
    RUN_TEST(test_button_tap_and_bounce);
    RUN_TEST(test_setup_window);
    RUN_TEST(test_setup_only_accepts_network_credentials);
    RUN_TEST(test_travel_requires_hold_and_stopped_silent_bus);
    RUN_TEST(test_travel_disqualified_by_any_peer_or_edge);
    RUN_TEST(test_five_networks_update_forget_and_restore);
    RUN_TEST(test_join_order_and_no_station_in_travel_mode);
    RUN_TEST(test_local_stop_and_restart);
    RUN_TEST(test_quiet_requires_clean_window_after_wake);
    RUN_TEST(test_noise_only_starts_the_wait_again);
    RUN_TEST(test_startup_ack_precedes_discovery);
    RUN_TEST(test_supply_allows_the_boards_own_load);
    RUN_TEST(test_supply_needs_a_steady_plausible_start);
    RUN_TEST(test_fault_reports_stay_few);
    RUN_TEST(test_fault_types);
    return UNITY_END();
}
