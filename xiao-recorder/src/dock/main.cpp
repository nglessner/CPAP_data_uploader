#include <Arduino.h>
#include <atomic>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include "dock_config.h"
#include "dock_recorder.h"
#include "gate.h"
#include "ntp.h"
#include "radio.h"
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
    void inhibitRadio() override { radio::revoke(); }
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

// Uploaded with the recordings, so a dock that stopped can say why after the
// next power-up. Never put anything here that names the machine.
void CardSink::mark(const char* why) {
    uint32_t now = millis();
    JsonDocument d;
    d["why"] = why;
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
    if (!radio::startTask()) return trip("radio");
#endif
    protocolBeat.store(millis());
    heartbeat.store(millis());
    if (xTaskCreatePinnedToCore(drainTask, "can-rx", 4096, nullptr, 12, nullptr, 0) != pdPASS)
        return trip("setup");
#endif
#ifdef DOCK_DUMMY_BUS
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
    if (ready) {
        uint32_t errors = damaged.load();
        if (errors != lastDamage) {
            lastDamage = errors;
            recorder.radio.uncertain();
            radio::revoke();
        }
        if (restart.canQualify() && GateDriver::armed()) recorder.begin(now);
        while (const Message* msg = drain.front()) {
            recorder.receive(*msg);
            if (!recorder.radio.allow(millis())) radio::revoke();
            drain.pop();
        }
        now = millis();
        recorder.tick(now);
        now = millis();  // a request can wait for a busy bus
        if (recorder.fault() != Fault::None || rxFault.load()) trip("send-failed");
        if (ready && (now - sampled >= 20 || pressed == Press::Setup)) {
            sampled = now;
            // Supply and card trouble keep the radio off. Neither is a
            // danger to the bus, so recording goes on.
            recorder.radio.voltage(supply.add(analogReadMilliVolts(VIN)) && store::writerHealthy(), now);
            radio::permit(recorder.radio.allow(now), recorder.radio.upload(now));
#ifdef DOCK_DUMMY_BUS
            if (pressed == Press::Setup) radio::toggleSetup();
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
    if (travel.eligible() && (now - sampled >= 20 || pressed != Press::None)) {
        sampled = now;
        bool healthy = supply.add(analogReadMilliVolts(VIN)) && store::writerHealthy();
        bool open = travel.request(pressed, healthy);
        if (travel.eligible()) radio::travelSetup(open, pressed == Press::Setup);
        else radio::revoke();
    }
#endif
    // Dark at night: the light only answers the button, or shows open setup.
    static bool asked = false;
    static uint32_t askedAt = 0;
    if (down) { asked = true; askedAt = now; }
    if (now - askedAt >= 10000) asked = false;
    uint32_t period = !ready ? 100 : !store::status().cardOk ? 350 : 1500;
    bool lit = now % period < 50;
#ifdef DOCK_DUMMY_BUS
    if (travel.eligible()) lit = now % 1500 < 50 || (now % 1500 >= 200 && now % 1500 < 250);
#endif
    lit = lit && asked;
#ifdef DOCK_DUMMY_BUS
    if (radio::serving()) lit = true;
#endif
    digitalWrite(LED_BUILTIN, lit ? LOW : HIGH);
    delay(5);
}
