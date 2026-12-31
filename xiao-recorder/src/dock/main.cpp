#include <Arduino.h>
#include <atomic>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include "dock_recorder.h"
#include "gate.h"
#include "ntp.h"
#include "radio.h"
#include "store.h"

namespace {
using namespace dock;

constexpr int BUTTON = 44, VIN = 4;
Drain drain;
Button button;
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
    GateDriver::trip();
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

#if defined(DOCK_LISTEN_ONLY) || defined(DOCK_DUMMY_BUS)
void drainTask(void*) {
    GateDriver gate;
    uint32_t damage = 0;
    if (gate.listen()) {
        while (gate.poll(drain, damage)) {
            uint32_t protocol = protocolBeat.load();
            uint32_t now = millis();
            if (now - protocol > 100 || !store::writerHealthy()) break;
            heartbeat.store(now);
            damaged.store(damage);
        }
    }
#ifdef DOCK_DUMMY_BUS
    busExit = gate.stop();
#else
    gate.stop();
#endif
    radio::revoke();
    drain.lost();
    rxFault.store(true);
    vTaskDelete(nullptr);
}
#endif

void trip() {
    shutdown();
    restart.trip();
    recorder.stop();
    ready = false;
}

}  // namespace

void setup() {
    GateDriver::standby();
    pinMode(BUTTON, INPUT_PULLUP);
    pinMode(LED_BUILTIN, OUTPUT);
    analogSetPinAttenuation(VIN, ADC_0db);
    Serial.begin(115200);
    Serial.setTxTimeoutMs(0);
    restart = RestartPolicy(esp_reset_reason() == ESP_RST_POWERON);
    if (esp_register_shutdown_handler(shutdown) != ESP_OK ||
        esp_task_wdt_init(15, true) != ESP_OK || esp_task_wdt_add(nullptr) != ESP_OK ||
        !psramFound() || !store::begin()) return trip();
#if defined(DOCK_LISTEN_ONLY) || defined(DOCK_DUMMY_BUS)
    if (!restart.canQualify()) return trip();
#ifdef DOCK_DUMMY_BUS
    // Require the bench supply to be present and stable before waking U3.
    for (int i = 0; i < 6; ++i) {
        if (i) delay(20);
        if (!RadioPolicy::voltageOk(analogReadMilliVolts(VIN))) return trip();
    }
    if (!radio::startTask()) return trip();
#endif
    protocolBeat.store(millis());
    heartbeat.store(millis());
    if (xTaskCreatePinnedToCore(drainTask, "can-rx", 4096, nullptr, 12, nullptr, 0) != pdPASS)
        return trip();
#endif
#ifdef DOCK_DUMMY_BUS
    waitingForStop = radio::setupAvailable();
#endif
    ready = true;
}

void loop() {
    esp_task_wdt_reset();
    uint32_t now = millis();
    Press press = button.update(digitalRead(BUTTON) == LOW, now);
#ifdef DOCK_DUMMY_BUS
    // Also counts between a failed probe and the receiver's stop.
    if (waitingForStop && press == Press::Hold) heldToStop = true;
#endif
    if (ready && press == Press::Hold) trip();
#if defined(DOCK_LISTEN_ONLY) || defined(DOCK_DUMMY_BUS)
    static uint32_t lastDamage = 0, sampled = 0;
    if (ready) protocolBeat.store(now);
    uint32_t beat = heartbeat.load();
    if (ready && (rxFault.load() || millis() - beat > 100)) trip();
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
        if (recorder.fault() != Fault::None || rxFault.load()) trip();
        if (ready && (now - sampled >= 20 || press == Press::Setup)) {
            sampled = now;
            uint32_t mv = analogReadMilliVolts(VIN);
            recorder.radio.voltage(mv, now);
#ifdef DOCK_DUMMY_BUS
            if (mv < 200 || mv > 280) return trip();
#endif
            radio::permit(recorder.radio.allow(now), recorder.radio.upload(now));
#ifdef DOCK_DUMMY_BUS
            if (press == Press::Setup) radio::toggleSetup();
#endif
            sink.syncClock();
        }
    }
#endif
#ifdef DOCK_DUMMY_BUS
    if (!ready && waitingForStop && rxFault.load()) {
        waitingForStop = false;
        travel.stopped(busExit, heldToStop, recorder.fault() == Fault::Send);
    }
    if (travel.eligible() && (now - sampled >= 20 || press != Press::None)) {
        sampled = now;
        bool healthy = store::writerHealthy() && RadioPolicy::voltageOk(analogReadMilliVolts(VIN));
        bool open = travel.request(press, healthy);
        if (travel.eligible()) radio::travelSetup(open, press == Press::Setup);
        else radio::revoke();
    }
#endif
    uint32_t period = !ready ? 100 : !store::status().cardOk ? 350 : 1500;
    bool lit = now % period < 50;
#ifdef DOCK_DUMMY_BUS
    if (travel.eligible()) lit = now % 1500 < 50 || (now % 1500 >= 200 && now % 1500 < 250);
    if (radio::serving()) lit = true;
#endif
    digitalWrite(LED_BUILTIN, lit ? LOW : HIGH);
    delay(5);
}
