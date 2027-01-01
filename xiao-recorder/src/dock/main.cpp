#include <Arduino.h>
#include <atomic>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include "dock_config.h"
#include "dock_recorder.h"
#include "gate.h"
#include "ntp.h"
#include "push.h"
#include "radio.h"
#include "report.h"
#include "store.h"

namespace {
using namespace dock;

constexpr int VIN = 4, SERVICE = 44;
Supply supply(SUPPLY_FLOOR_MV);
#ifdef DOCK_DUMMY_BUS
constexpr const char* BUILD = "bench";
#elif defined(DOCK_LISTEN_ONLY)
constexpr const char* BUILD = "listen";
#else
constexpr const char* BUILD = "standby";
#endif
Drain drain;
Button press;
std::atomic<bool> rxFault{false};
std::atomic<uint32_t> heartbeat{0}, protocolBeat{0}, damaged{0};
bool ready = false;
#ifdef DOCK_DUMMY_BUS
BusExit busExit = BusExit::Fault;  // Published by rxFault.store after TWAI stops.
TravelSetup travel;
bool waitingForStop = false, heldToStop = false;
RTC_NOINIT_ATTR uint32_t keptTries;
FaultReport faults(keptTries);
struct { std::string stat; unsigned number; } words[FaultReport::KINDS];
bool listening = false, radioUp = false;
#endif
RestartPolicy restart(false);

void shutdown() {
    GateDriver::trip("restart");
    radio::revoke();
}

class CardSink final : public Sink {
    struct Sample { uint64_t machine, monotonic; };
    Sample ticks_[1000];
    size_t count_ = 0;
    uint64_t last_ = 0;
    Sample latest_ = {};
  public:
    void inhibitRadio(bool always) override {
#ifdef DOCK_DUMMY_BUS
        if (!always && faults.trying()) return;
#endif
        radio::revoke();
    }
    bool request(Read op, uint32_t id) override {
        return GateDriver::request(op, id);
    }
    void block(const as11::Bytes& b, uint64_t end, bool) override {
        store::block(b);
        uint64_t now = esp_timer_get_time() / 1000;
        latest_ = {end, now};
        if ((!last_ || now - last_ >= 60000) && count_ < 1000) {
            ticks_[count_++] = {end, now};
            last_ = now;
        }
    }
    void event(const std::string& json) override { store::event(json); }
    void mark(const char* why) override;
    std::string note(const char* why, const char* type);
    void endSession() override {
        if (latest_.machine && latest_.monotonic != last_ && count_ < 1000)
            ticks_[count_++] = latest_;
        latest_ = {};
        last_ = 0;
        store::endSession();
    }
    void syncClock() {
        if (!count_ || !ntp::synced()) return;
        uint64_t now = esp_timer_get_time() / 1000, utc = ntp::utcMs();
        for (size_t i = 0; i < count_; ++i)
            store::time(ticks_[i].machine, utc - (now - ticks_[i].monotonic));
        count_ = 0;
    }
} sink;
Recorder recorder(sink);

// Uploaded with the recordings, and a fault also by itself at once. Never
// put anything here that names the machine.
std::string CardSink::note(const char* why, const char* type) {
    uint32_t now = millis();
    JsonDocument d;
    d["why"] = why;
    if (type) d["type"] = type;
    d["build"] = BUILD;
    d["upMs"] = now;
    d["reset"] = (int)esp_reset_reason();
    d["gate"] = GateDriver::reason();
    recorder.describe(d.as<JsonObject>(), now);
    d["busErrors"] = damaged.load();
    d["mv"] = supply.level();
    d["idleMv"] = supply.baseline();
    if (ready) {
        store::Status card = store::status();
        d["cardOk"] = card.cardOk;
        d["cardErrors"] = card.errors;
        d["dropped"] = card.dropped;
    }
    std::string json;
    serializeJson(d, json);
    store::note(json);
    return json;
}

#ifdef DOCK_DUMMY_BUS
// Written down when it happens, and sent as it was then.
void describe(FaultReport::Kind kind, const char* why, const char* type) {
    static unsigned number = 10000;  // the card's own files count up from zero
    words[kind] = {sink.note(why, type), --number};
}
#endif

void CardSink::mark(const char* why) {
#ifdef DOCK_DUMMY_BUS
    if (!strcmp(why, "lockout")) return describe(FaultReport::Stop, why, faultType(GateDriver::reason()));
#endif
    note(why, nullptr);
}

#if defined(DOCK_LISTEN_ONLY) || defined(DOCK_DUMMY_BUS)
void drainTask(void*) {
    GateDriver gate;
    uint32_t damage = 0;
    if (gate.listen()) {
        while (gate.poll(drain, damage)) {
            uint32_t protocol = protocolBeat.load();
            uint32_t now = millis();
            // A stalled protocol task sends nothing. The message queue fills
            // after about 1.6 s of recording, which stops the dock anyway.
            if (now - protocol > 1000) {
                GateDriver::trip("protocol-stall");
                break;
            }
            heartbeat.store(now);
            damaged.store(damage);
        }
    }
#ifdef DOCK_DUMMY_BUS
    busExit = gate.stop();
#else
    gate.stop();
#endif
    rxFault.store(true);
    radio::revoke();
    drain.lost();
    vTaskDelete(nullptr);
}
#endif

void trip(const char* why) {
    GateDriver::trip(why);
    radio::revoke();
    restart.trip();
    recorder.stop();
    ready = false;
}

#ifdef DOCK_DUMMY_BUS
// Whether Wi-Fi may be on for a fault report now.
bool reportNow(bool supplyOk, bool undisturbed, uint32_t now) {
    static bool offered = false;
    if (!faults.update(supplyOk, undisturbed, now)) return offered = false;
    if (!radioUp) {  // stopped before it was started
        static bool tried = false;
        if (tried) return false;
        tried = true;
        radioUp = radio::startTask();
    }
    if (!radioUp || !radio::sends()) return false;
    FaultReport::Kind kind = faults.current();
    if (!offered) offered = report::offer(store::bootName(), words[kind].number, words[kind].stat);
    else if (report::taken()) {
        faults.sent();
        return offered = false;
    }
    return offered;
}
#endif

}  // namespace

void setup() {
    GateDriver::standby();
    pinMode(SERVICE, INPUT_PULLUP);
    digitalWrite(LED_BUILTIN, HIGH);  // off
    pinMode(LED_BUILTIN, OUTPUT);
    analogSetPinAttenuation(VIN, ADC_0db);
    Serial.begin(115200);
    Serial.setTxTimeoutMs(0);
    // Above the card writer: a card can keep the CPU busy for half a second.
    vTaskPrioritySet(nullptr, 4);
    restart = RestartPolicy(esp_reset_reason() == ESP_RST_POWERON);
#ifdef DOCK_DUMMY_BUS
    if (esp_reset_reason() == ESP_RST_POWERON) keptTries = 0;
    // Wi-Fi may be what the supply could not carry.
    if (esp_reset_reason() == ESP_RST_BROWNOUT) keptTries = FaultReport::TRIES;
#endif
    if (esp_register_shutdown_handler(shutdown) != ESP_OK ||
        esp_task_wdt_init(15, true) != ESP_OK || esp_task_wdt_add(nullptr) != ESP_OK ||
        !psramFound() || !store::begin()) return trip("setup");
    sink.mark("boot");
#if defined(DOCK_LISTEN_ONLY) || defined(DOCK_DUMMY_BUS)
    if (!restart.canQualify()) return trip("reset");
#ifdef DOCK_DUMMY_BUS
    // Learn this board's idle reading before waking U3 or the radio.
    for (uint32_t from = millis(); !supply.ready() && millis() - from < 5000; delay(20))
        supply.add(analogReadMilliVolts(VIN));
    if (!supply.ready()) return trip("supply");
    if (!(radioUp = radio::startTask())) return trip("radio");
#endif
    protocolBeat.store(millis());
    heartbeat.store(millis());
    if (xTaskCreatePinnedToCore(drainTask, "can-rx", 4096, nullptr, 12, nullptr, 0) != pdPASS)
        return trip("setup");
#endif
#ifdef DOCK_DUMMY_BUS
    listening = true;
    waitingForStop = radio::setupAvailable();
#endif
    ready = true;
}

void loop() {
    esp_task_wdt_reset();
    uint32_t now = millis();
    bool down = digitalRead(SERVICE) == LOW;
    Press pressed = press.update(down, now);
#ifdef DOCK_DUMMY_BUS
    // Also counts between a failed probe and the receiver's stop.
    if (waitingForStop && pressed == Press::Hold) heldToStop = true;
#endif
    if (ready && pressed == Press::Hold) trip("button");
#if defined(DOCK_LISTEN_ONLY) || defined(DOCK_DUMMY_BUS)
    static uint32_t lastDamage = 0, sampled = 0;
    if (ready) protocolBeat.store(now);
    uint32_t beat = heartbeat.load();
    if (ready && (rxFault.load() || millis() - beat > 100)) trip("receiver-stall");
#ifdef DOCK_DUMMY_BUS
    // Recording goes first: a report ends when messages pile up.
    static bool undisturbed = true;
    if (drain.waiting() >= SLOTS / 2 || GateDriver::backlog() >= RX_DEPTH / 8) undisturbed = false;
#endif
    if (ready) {
        uint32_t errors = damaged.load();
        if (errors != lastDamage) {
            lastDamage = errors;
            recorder.radio.uncertain();
            radio::revoke();
#ifdef DOCK_DUMMY_BUS
            undisturbed = false;
#endif
        }
        if (restart.canQualify() && GateDriver::armed()) recorder.begin(now);
        while (const Message* msg = drain.front()) {
            recorder.receive(*msg);
            if (!recorder.radio.allow(millis())) sink.inhibitRadio(false);
            drain.pop();
        }
#ifdef DOCK_DUMMY_BUS
        static State was = State::Unknown;
        if (was != State::Therapy && recorder.state() == State::Therapy) faults.therapyStarted(now);
        was = recorder.state();
#endif
        now = millis();
        recorder.tick(now);
        now = millis();  // a request can wait for a busy bus
        if (recorder.fault() != Fault::None || rxFault.load()) trip("send-failed");
        if (ready && (now - sampled >= 20 || pressed == Press::Setup)) {
            sampled = now;
            // Supply and card trouble keep the radio off. Neither is a
            // danger to the bus, so recording goes on.
            bool supplyOk = supply.add(analogReadMilliVolts(VIN));
            recorder.radio.voltage(supplyOk && store::writerHealthy(), now);
            bool allowed = recorder.radio.allow(now), reporting = false;
#ifdef DOCK_DUMMY_BUS
            bool cardBad = !store::status().cardOk || !store::writerHealthy();
            if (faults.lasting(FaultReport::Card, cardBad, now)) describe(FaultReport::Card, "fault", "card");
            if (faults.lasting(FaultReport::Supply, !supplyOk, now)) describe(FaultReport::Supply, "fault", "supply");
            reporting = reportNow(supplyOk, undisturbed, now);
            undisturbed = true;
#endif
            radio::permit(allowed, recorder.radio.upload(now), reporting);
#ifdef DOCK_DUMMY_BUS
            if (pressed == Press::Setup && allowed) radio::toggleSetup();
#endif
            // The receiver may have stopped since the check above.
            if (rxFault.load()) radio::revoke();
            sink.syncClock();
        }
    }
#endif
#ifdef DOCK_DUMMY_BUS
    if (!ready && waitingForStop && rxFault.load()) {
        waitingForStop = false;
        travel.stopped(busExit, heldToStop, recorder.fault() == Fault::Send);
    }
    // U3 is asleep and the CAN driver stopped before Wi-Fi may report it. A
    // dock stopped by hand has no fault, nor one that never heard an AirSense
    // and got no answer to its first frame.
    static bool stopped = false, tell = false;
    static int64_t stoppedUs = 0;
    if (!ready && !stopped && !waitingForStop && (!listening || rxFault.load()) && GateDriver::asleep()) {
        stopped = true;
        stoppedUs = esp_timer_get_time();
        tell = strcmp(GateDriver::reason(), "button") &&
               !(busExit == BusExit::FirstProbeFailed && recorder.fault() == Fault::Send);
        if (tell) faults.stopped();
    }
    if (tell && now - sampled >= 20) {
        sampled = now;
        bool supplyOk = supply.add(analogReadMilliVolts(VIN));
        radio::permit(false, false, reportNow(supplyOk, true, now));
    }
    if (travel.eligible() && (now - sampled >= 20 || pressed != Press::None)) {
        sampled = now;
        bool healthy = supply.add(analogReadMilliVolts(VIN)) && store::writerHealthy();
        bool open = travel.request(pressed, healthy);
        if (travel.eligible()) radio::travelSetup(open, pressed == Press::Setup);
        else radio::revoke();
    }
#endif
    // Dark at night: the light answers the button, or shows open setup.
    // Countable, because in the case it may only show as a glow: 2 stopped,
    // 3 card, 4 Wi-Fi or upload.
    static bool asked = false;
    static uint32_t askedAt = 0;
    if (down) { asked = true; askedAt = now; }
    if (now - askedAt >= 10000) asked = false;
    unsigned code = !ready ? 2 : !store::status().cardOk ? 3 : 0;
#ifdef DOCK_DUMMY_BUS
    if (!code && (push::status().failed || faults.gaveUp())) code = 4;
#endif
    bool lit = blinking(code, now - askedAt);
#ifdef DOCK_DUMMY_BUS
    if (travel.eligible()) lit = now % 1500 < 50 || (now % 1500 >= 200 && now % 1500 < 250);
#endif
    lit = lit && asked;
#ifdef DOCK_DUMMY_BUS
    if (radio::serving()) lit = true;
    // By itself only for a stop that could not be sent. There is no clock to
    // tell the night by, so from 12 to 20 hours after it, each day.
    int64_t hours = (esp_timer_get_time() - stoppedUs) / 3600000000 % 24;
    if (faults.due(FaultReport::Stop) && hours >= 12 && hours < 20) lit = blinking(2, now);
#endif
    digitalWrite(LED_BUILTIN, lit ? LOW : HIGH);
    delay(5);
}
