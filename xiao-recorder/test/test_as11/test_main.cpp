// Expected bytes come from cpap-relay's Python implementation.
#include <unity.h>

#include <string>
#include <vector>
#include "frame.h"
#include "as11_push.h"
#include "stream.h"

using as11::Bytes;

void setUp() {}
void tearDown() {}

static std::string hex(const Bytes& b) {
    std::string out;
    char pair[3];
    for (uint8_t x : b) {
        snprintf(pair, sizeof pair, "%02x", x);
        out += pair;
    }
    return out;
}

static Bytes bytes(const char* s) { return Bytes(s, s + strlen(s)); }

static const char* const REPORTS[] = {
    R"({"startTime":"2026-12-25T04:00:00.000Z","intervalMs":40,"data":[{"PatientFlow":[0.0,-0.0125,null,0.5,40.0]},{"MaskPressure":[10.01,10.02,-3.456,null,9.999]}]})",
    R"({"startTime":"2026-12-25T04:00:00.200Z","intervalMs":40,"data":[{"PatientFlow":[0.1,-0.0125,null,0.5,40.0]},{"MaskPressure":[10.01,10.02,-3.456,null,9.999]}]})",
    R"({"startTime":"2026-12-25T04:00:00.400Z","intervalMs":40,"data":[{"PatientFlow":[0.2,-0.0125,null,0.5,40.0]},{"MaskPressure":[10.01,10.02,-3.456,null,9.999]}]})",
    R"({"startTime":"2026-12-25T04:00:00.600Z","intervalMs":40,"data":[{"PatientFlow":[0.30000000000000004,-0.0125,null,0.5,40.0]},{"MaskPressure":[10.01,10.02,-3.456,null,9.999]}]})",
    R"({"startTime":"2026-12-25T04:00:00.800Z","intervalMs":40,"data":[{"PatientFlow":[0.4,-0.0125,null,0.5,40.0]},{"MaskPressure":[10.01,10.02,-3.456,null,9.999]},{"Leak":[0.042]},{"HeartRate":[61.5]},{"SpO2":[null]},{"MaskPressure-TwoSecond":[10.2]}]})",
    R"({"startTime":"2026-12-25T04:00:01.000Z","intervalMs":40,"data":[{"PatientFlow":[1,2,3,4,5]},{"MaskPressure":[1,2,3]}]})",
    R"({"startTime":"2026-12-25T04:00:05.040Z","intervalMs":40,"data":[{"PatientFlow":[1,2]},{"MaskPressure":[1,2]},{"_TGT":[7.5]}]})",
};
static const char* const BLOCKS[] = {
    "4344533101052800000a5baba201000003313233010019000000f3ff0080f401ff7f6400f3ff0080f401ff7fc800f3ff0080f401ff7f2c01f3ff0080f401ff7f9001f3ff0080f401ff7f02001900e903ea03a6fe0080e803e903ea03a6fe0080e803e903ea03a6fe0080e803e903ea03a6fe0080e803e903ea03a6fe0080e80303010100fc03060101002a000d0101003e00",
    "4344533101022800e80d5baba20100000331323301000500e803d007b80ba00f8813020005006400c8002c0100800080",
    "4344533101032800b01d5baba20100000331323301000200e803d007020002006400c8000e010100ee02",
};

void test_reports_become_the_reference_blocks() {
    std::vector<std::string> got;
    std::vector<uint64_t> ends;
    std::vector<bool> full;
    as11::SecondAssembler assembler([&](const Bytes& b, uint64_t end, bool isFull) {
        got.push_back(hex(b));
        ends.push_back(end);
        full.push_back(isFull);
    });
    assembler.setSerial("123");
    for (const char* text : REPORTS) {
        JsonDocument doc;
        TEST_ASSERT_FALSE(deserializeJson(doc, text));
        assembler.onStreamData(doc.as<JsonObjectConst>());
    }
    assembler.flush();
    TEST_ASSERT_EQUAL(sizeof BLOCKS / sizeof *BLOCKS, got.size());
    for (size_t i = 0; i < got.size(); i++) TEST_ASSERT_EQUAL_STRING(BLOCKS[i], got[i].c_str());
    TEST_ASSERT_TRUE((full == std::vector<bool>{true, false, false}));
    TEST_ASSERT_TRUE(ends[0] == as11::isoToMs("2026-12-25T04:00:01.000Z"));
}

void test_times() {
    TEST_ASSERT_TRUE(as11::isoToMs("2026-10-17T14:02:33.656Z") == 1792245753656ULL);
    TEST_ASSERT_TRUE(as11::isoToMs("2028-02-29T00:00:00Z") == 1835395200000ULL);
    TEST_ASSERT_TRUE(as11::isoToMs("later") == 0);
    TEST_ASSERT_TRUE(as11::isoToMs(nullptr) == 0);
}

void test_frame_matches_the_reference() {
    TEST_ASSERT_EQUAL_STRING("bebafeca93030800c5f85d44476e769d7b226964223a317d",
                             hex(as11::buildFrame(as11::APP_PLAIN, bytes("{\"id\":1}"))).c_str());
}

void test_frames_survive_noise_splits_and_damage() {
    Bytes good = as11::buildFrame(0x0392, bytes("first")), last = as11::buildFrame(0x0392, bytes("last"));
    Bytes damaged = as11::buildFrame(0x0392, bytes("damaged"));
    damaged.back() ^= 1;
    Bytes cut = as11::buildFrame(0x0392, Bytes(300, 'x'));
    cut.resize(100);

    Bytes wire = bytes("noise");
    for (const Bytes& part : {good, damaged, cut, last}) wire.insert(wire.end(), part.begin(), part.end());

    as11::Reassembler r;
    std::vector<std::string> got;
    for (uint8_t b : wire) {
        r.feed(&b, 1);
        as11::Frame f;
        while (r.next(f)) got.emplace_back(f.payload.begin(), f.payload.end());
    }
    TEST_ASSERT_EQUAL(2, got.size());
    TEST_ASSERT_EQUAL_STRING("first", got[0].c_str());
    TEST_ASSERT_EQUAL_STRING("last", got[1].c_str());
}

// A server that keeps one file, and loses the answer to some requests.
struct Server {
    std::string has;
    std::vector<int> lost;
    int requests = 0;
    as11::Answer append(uint32_t offset, const std::string& data) {
        bool fits = offset == has.size();
        if (fits) has += data;
        requests++;
        for (int n : lost)
            if (n == requests) return {0, 0};
        return {fits ? 200 : 409, (uint32_t)has.size()};
    }
};

bool pushTo(Server& server, const std::string& card) {
    std::string buf;
    return as11::pushFile(
        card.size(), [&](uint32_t from) { return (buf = card.substr(from, 4)).size(); },
        [&](uint32_t offset, size_t n) { return server.append(offset, n ? buf : ""); });
}

void test_push_continues_where_the_server_is() {
    const std::string card = "one night of data";
    Server s;
    s.lost = {3};
    TEST_ASSERT_FALSE(pushTo(s, card));    // stored, but the answer got lost
    TEST_ASSERT_EQUAL(8, s.has.size());
    TEST_ASSERT_TRUE(pushTo(s, card));
    TEST_ASSERT_EQUAL_STRING(card.c_str(), s.has.c_str());
    TEST_ASSERT_TRUE(pushTo(s, card + "!"));    // the file grew
    TEST_ASSERT_EQUAL_STRING((card + "!").c_str(), s.has.c_str());
    int before = s.requests;
    TEST_ASSERT_TRUE(pushTo(s, card + "!"));
    TEST_ASSERT_EQUAL(before + 1, s.requests);    // nothing new: one question
}

void test_push_gives_up_instead_of_looping() {
    int sends = 0;
    auto read = [](uint32_t) { return (size_t)4; };
    TEST_ASSERT_FALSE(as11::pushFile(9, read, [&](uint32_t, size_t) { sends++; return as11::Answer{401, 0}; }));
    TEST_ASSERT_EQUAL(1, sends);
    TEST_ASSERT_FALSE(as11::pushFile(9, read, [&](uint32_t, size_t) { sends++; return as11::Answer{409, 0}; }));
    TEST_ASSERT_EQUAL(3, sends);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_reports_become_the_reference_blocks);
    RUN_TEST(test_times);
    RUN_TEST(test_frame_matches_the_reference);
    RUN_TEST(test_frames_survive_noise_splits_and_damage);
    RUN_TEST(test_push_continues_where_the_server_is);
    RUN_TEST(test_push_gives_up_instead_of_looping);
    return UNITY_END();
}
