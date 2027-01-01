#include "build.h"
#include "sim.h"

#include <ArduinoJson.h>
#include <fcntl.h>
#include <stdarg.h>
#include <ucontext.h>
#include <algorithm>
#include <deque>
#include <memory>
#include <utility>
#include "dock_can.h"
#include "frame.h"
#include "push.h"
#include "report.h"

// ---------------------------------------------------------------- tasks

struct SimTask {
    ucontext_t context;
    std::unique_ptr<char[]> stack;
    std::string name;
    std::function<void()> body;
    int priority;
    uint64_t wake = 0;
    std::function<bool()> ready;
    uint32_t notified = 0, turn = 0;
    bool done = false, watched = false;
    uint64_t fed = 0;
};
struct SimQueue { std::deque<std::vector<uint8_t>> items; uint32_t depth, size; };

namespace sim {
namespace {

uint64_t clockUs = 0, watchdogUs = 0;
std::vector<std::unique_ptr<SimTask>> tasks;
SimTask* current = nullptr;
ucontext_t scheduler;
std::multimap<uint64_t, std::function<void()>> events;
uint32_t turns = 0;

void entry() {
    current->body();
    current->done = true;
    swapcontext(&current->context, &scheduler);
}

// Blocks the running task for up to `us`, or until `ready`.
bool block(uint64_t us, std::function<bool()> ready = nullptr) {
    if (!current) fail(__FILE__, __LINE__, "the test itself cannot wait here");
    current->wake = us == UINT64_MAX ? us : clockUs + us;
    current->ready = std::move(ready);
    swapcontext(&current->context, &scheduler);
    bool ok = current->ready && current->ready();
    current->ready = nullptr;
    return ok;
}

uint64_t ticks(TickType_t t) { return t == portMAX_DELAY ? UINT64_MAX : t * 1000ULL; }

void runUntil(uint64_t end) {
    uint32_t still = 0;
    for (;;) {
        while (!events.empty() && events.begin()->first <= clockUs) {
            auto what = std::move(events.begin()->second);
            events.erase(events.begin());
            what();
        }
        SimTask* best = nullptr;
        for (auto& t : tasks) {
            if (t->done || !(t->wake <= clockUs || (t->ready && t->ready()))) continue;
            if (!best || t->priority > best->priority || (t->priority == best->priority && t->turn < best->turn))
                best = t.get();
        }
        if (best) {
            if (++still > 1000000) fail(__FILE__, __LINE__, best->name + " never waits");
            if (best->watched && watchdogUs && clockUs - best->fed > watchdogUs)
                fail(__FILE__, __LINE__, "watchdog: " + best->name);
            best->turn = ++turns;
            best->wake = UINT64_MAX;
            current = best;
            swapcontext(&scheduler, &best->context);
            current = nullptr;
            continue;
        }
        still = 0;
        uint64_t next = events.empty() ? UINT64_MAX : events.begin()->first;
        for (auto& t : tasks) if (!t->done) next = std::min(next, t->wake);
        if (next > end) break;
        clockUs = next;
    }
    clockUs = end;
}

SimTask* create(const char* name, std::function<void()> body, int priority) {
    tasks.emplace_back(new SimTask);
    SimTask* t = tasks.back().get();
    t->name = name;
    t->body = std::move(body);
    t->priority = priority;
    constexpr size_t STACK = 512 * 1024;
    t->stack.reset(new char[STACK]);
    getcontext(&t->context);
    t->context.uc_stack.ss_sp = t->stack.get();
    t->context.uc_stack.ss_size = STACK;
    t->context.uc_link = nullptr;
    makecontext(&t->context, entry, 0);
    return t;
}

}  // namespace

void fail(const char* file, int line, const std::string& what) {
    printf("%s:%d: at %.3f s: %s\n", file, line, clockUs / 1e6, what.c_str());
    fflush(stdout);
    _Exit(1);
}
void run(double s) { runUntil(clockUs + uint64_t(s * 1e6)); }
void skip(double hours) {
    clockUs += uint64_t(hours * 3600e6);
    for (auto& t : tasks) t->fed = clockUs;
    run(5);
}
bool until(std::function<bool()> done, double s) {
    uint64_t end = clockUs + uint64_t(s * 1e6);
    while (!done() && clockUs < end) runUntil(std::min(end, clockUs + 1000));
    return done();
}
void at(double s, std::function<void()> what) { events.emplace(clockUs + uint64_t(s * 1e6), std::move(what)); }
void spawn(const char* name, std::function<void()> body, int priority) { create(name, std::move(body), priority); }
void boot() { spawn("loop", [] { setup(); for (;;) loop(); }, 1); }
double now() { return clockUs / 1e6; }

}  // namespace sim

BaseType_t xTaskCreatePinnedToCore(void (*fn)(void*), const char* name, uint32_t, void* arg, int priority,
                                   TaskHandle_t* out, int) {
    SimTask* t = sim::create(name, [=] { fn(arg); }, priority);
    if (out) *out = t;
    return pdPASS;
}
void vTaskDelete(TaskHandle_t) {
    sim::current->done = true;
    swapcontext(&sim::current->context, &sim::scheduler);
}
void vTaskDelay(TickType_t t) { sim::block(sim::ticks(t)); }
void vTaskPrioritySet(TaskHandle_t t, int priority) { (t ? t : sim::current)->priority = priority; }
uint32_t ulTaskNotifyTake(BaseType_t, TickType_t t) {
    SimTask* self = sim::current;
    sim::block(sim::ticks(t), [=] { return self->notified > 0; });
    uint32_t n = self->notified;
    self->notified = 0;
    return n;
}
void xTaskNotifyGive(TaskHandle_t t) { ++t->notified; }
QueueHandle_t xQueueCreateStatic(uint32_t depth, uint32_t size, uint8_t*, StaticQueue_t*) {
    return new SimQueue{{}, depth, size};
}
uint32_t uxQueueMessagesWaiting(QueueHandle_t q) { return q->items.size(); }
BaseType_t xQueueSend(QueueHandle_t q, const void* item, TickType_t t) {
    if (q->items.size() >= q->depth && (!t || !sim::block(sim::ticks(t), [=] { return q->items.size() < q->depth; })))
        return pdFALSE;
    auto* p = static_cast<const uint8_t*>(item);
    q->items.emplace_back(p, p + q->size);
    return pdTRUE;
}
BaseType_t xQueueReceive(QueueHandle_t q, void* item, TickType_t t) {
    if (q->items.empty() && (!t || !sim::block(sim::ticks(t), [=] { return !q->items.empty(); }))) return pdFALSE;
    memcpy(item, q->items.front().data(), q->size);
    q->items.pop_front();
    return pdTRUE;
}
SemaphoreHandle_t xSemaphoreCreateMutex() { return new SimQueue{{{0}}, 1, 1}; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t t) {
    uint8_t token;
    return xQueueReceive(s, &token, t);
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s) {
    uint8_t token = 0;
    return xQueueSend(s, &token, 0);
}

// ---------------------------------------------------------------- system, pins

SimSerial Serial;
SimGpio GPIO;
SimSpi SPI;
SimSd SD;

namespace sim {
uint32_t supplyMv = 239;
double litAt = -1, loopHang = 0;
bool button = false, heldDominant = false, spoilLosses = false, pushing = false;
esp_reset_reason_t reset = ESP_RST_POWERON;
twai_status_info_t can{};
std::vector<Frame> sent;
uint32_t acknowledged = 0, arbitrationsLost = 0;
AirSense airsense;
std::vector<std::string> requests;
Card card;
Wifi wifi;
Cloud cloud;
bool uploadFails = false, noServer = false;
uint32_t unread = 0;
std::map<std::string, std::string> nvs;

namespace {
int level[49];
bool installed = false, normal = false;
uint32_t alerts = 0, enabledAlerts = 0;
uint16_t edges = 0;
size_t depth = 0;
std::deque<twai_message_t> received;
constexpr int STB = 3, RX = 5, TX = 6, DETECT = 43, BUTTON = 44, POWER = 2;
bool hears() { return installed && can.state == TWAI_STATE_RUNNING && level[STB]; }
bool mounted = false;
}  // namespace

bool standby() { return !level[STB]; }
bool pinLatched() { return GPIO.func_out_sel_cfg[TX].func_sel == SIG_GPIO_OUT_IDX && level[TX]; }
}  // namespace sim

using namespace sim;

int SimSerial::printf(const char* format, ...) {
    if (!getenv("SIM_LOG")) return 0;
    va_list args;
    va_start(args, format);
    ::printf("%9.3f ", now());
    int n = vprintf(format, args);
    va_end(args);
    return n;
}
esp_reset_reason_t esp_reset_reason() { return sim::reset; }
esp_err_t esp_register_shutdown_handler(void (*)()) { return ESP_OK; }
esp_err_t esp_task_wdt_init(uint32_t s, bool) { watchdogUs = s * 1000000ULL; return ESP_OK; }
esp_err_t esp_task_wdt_add(TaskHandle_t) { current->watched = true; current->fed = clockUs; return ESP_OK; }
esp_err_t esp_task_wdt_reset() { current->fed = clockUs; return ESP_OK; }
int64_t esp_timer_get_time() { return clockUs; }
uint32_t esp_random() { return 0xd0c0; }
bool psramFound() { return true; }
void* ps_malloc(size_t n) { return malloc(n); }
uint32_t millis() { return clockUs / 1000; }
void delay(uint32_t ms) { block(ms * 1000ULL); }
void delayMicroseconds(uint32_t us) { block(us); }
void analogSetPinAttenuation(int, adc_attenuation_t) {}
uint32_t analogReadMilliVolts(int pin) {
    CHECK(pin == 4);
    if (double s = std::exchange(loopHang, 0)) block(uint64_t(s * 1e6));
    return supplyMv;
}

esp_err_t gpio_set_level(gpio_num_t pin, uint32_t value) { level[pin] = value; return ESP_OK; }
int gpio_get_level(gpio_num_t pin) {
    if (pin == RX) return !(heldDominant && level[STB]);
    if (pin == BUTTON) return !button;
    if (pin == DETECT) return !card.present;
    return level[pin];
}
esp_err_t gpio_config(const gpio_config_t*) { return ESP_OK; }
esp_err_t gpio_set_direction(gpio_num_t, gpio_mode_t) { return ESP_OK; }
void esp_rom_gpio_connect_out_signal(uint32_t pin, uint32_t signal, bool, bool) {
    GPIO.func_out_sel_cfg[pin].func_sel = signal;
}
void pinMode(int pin, int mode) { if (pin == LED_BUILTIN && mode == OUTPUT && !level[pin]) litAt = now(); }
void digitalWrite(int pin, int value) {
    level[pin] = value;
    if (pin == LED_BUILTIN && !value) litAt = now();
}
int digitalRead(int pin) { return gpio_get_level(pin); }
esp_err_t pcnt_unit_config(const pcnt_config_t*) { return ESP_OK; }
esp_err_t pcnt_counter_resume(int) { return ESP_OK; }
esp_err_t pcnt_counter_clear(int) { edges = 0; return ESP_OK; }
esp_err_t pcnt_get_counter_value(int, int16_t* out) { *out = edges & 0x7fff; return ESP_OK; }

// ---------------------------------------------------------------- bus

esp_err_t twai_driver_install(const twai_general_config_t* g, const twai_timing_config_t* t, const twai_filter_config_t*) {
    CHECK(!installed && t->bitrate == 1000000 && g->tx_io == TX && g->rx_io == RX);
    // The driver moves IO6 while U3 has to be asleep.
    CHECK(standby());
    installed = true;
    normal = g->mode == TWAI_MODE_NORMAL;
    enabledAlerts = g->alerts_enabled;
    depth = g->rx_queue_len;
    alerts = 0;
    can = {};
    received.clear();
    level[TX] = 1;
    GPIO.func_out_sel_cfg[TX].func_sel = TWAI_TX_IDX;
    return ESP_OK;
}
esp_err_t twai_driver_uninstall() { installed = false; return ESP_OK; }
esp_err_t twai_start() { can.state = TWAI_STATE_RUNNING; return ESP_OK; }
esp_err_t twai_stop() { can.state = TWAI_STATE_STOPPED; return ESP_OK; }
esp_err_t twai_receive(twai_message_t* out, TickType_t t) {
    if (!installed || can.state != TWAI_STATE_RUNNING) return ESP_ERR_INVALID_STATE;
    if (received.empty() && !block(ticks(t), [] { return !received.empty(); })) return ESP_ERR_TIMEOUT;
    *out = received.front();
    received.pop_front();
    can.msgs_to_rx = received.size() + unread;
    return ESP_OK;
}
esp_err_t twai_get_status_info(twai_status_info_t* out) { *out = can; return installed ? ESP_OK : ESP_ERR_INVALID_STATE; }
esp_err_t twai_read_alerts(uint32_t* out, TickType_t t) {
    if (!alerts && (!t || !block(ticks(t), [] { return alerts != 0; }))) { *out = 0; return ESP_ERR_TIMEOUT; }
    *out = alerts;
    alerts = 0;
    return ESP_OK;
}

namespace sim {
void raise(uint32_t a) { alerts |= a & enabledAlerts; }
void busError(int count) {
    if (!hears()) return;
    can.bus_error_count += count;
    edges += 5;
    if (normal) can.rx_error_counter += count;  // listen-only freezes the counters
    if (can.rx_error_counter >= 96) raise(TWAI_ALERT_ABOVE_ERR_WARN);
    raise(TWAI_ALERT_BUS_ERROR);
}

namespace {
std::deque<Frame> outgoing;
bool sending = false;
int refusals = 0;
bool waiting = false;     // the dock's frame, for the bus to get free
twai_message_t offered;
void hear(const twai_message_t& m);

void deliver(const Frame& f) {
    edges += 20;
    if (received.size() >= depth) {
        ++can.rx_missed_count;
        raise(TWAI_ALERT_RX_QUEUE_FULL);
        return;
    }
    twai_message_t m{};
    m.identifier = f.id;
    m.data_length_code = f.data.size();
    memcpy(m.data, f.data.data(), f.data.size());
    received.push_back(m);
    can.msgs_to_rx = received.size() + unread;
}

// The AirSense's transmitter. Unacknowledged it repeats the frame, first with
// error flags that spoil it for a listener. After 16 it is error-passive, and
// a listener starts to get the frame, again and again.
void service();
void fly(const twai_message_t& m) {
    sending = true;
    sent.push_back({m.identifier, {m.data, m.data + m.data_length_code}, now()});
    at(130e-6, [m] {
        can.msgs_to_tx = 0;
        if (airsense.on && !airsense.deaf) {
            raise(TWAI_ALERT_TX_SUCCESS);
            hear(m);
        } else {
            ++can.tx_failed_count;
            ++can.bus_error_count;
            can.tx_error_counter += 8;
            raise(TWAI_ALERT_TX_FAILED | TWAI_ALERT_BUS_ERROR);
        }
        service();
    });
}
void service() {
    if (std::exchange(waiting, false)) {
        if (outgoing.empty() || !airsense.on || offered.identifier < outgoing.front().id) return fly(offered);
        // The lower ID wins. The chip drops a single-shot frame that loses.
        ++arbitrationsLost;
        at(15e-6, [] { can.msgs_to_tx = 0; ++can.tx_failed_count; raise(TWAI_ALERT_TX_FAILED); });
        at(20e-6, [] { ++can.arb_lost_count; });
        if (spoilLosses) at(125e-6, [] { busError(); });
    }
    if (outgoing.empty() || !airsense.on) { sending = false; return; }
    sending = true;
    at(130e-6, [] {
        if (!airsense.on || outgoing.empty()) return service();
        if (hears() && normal) {
            deliver(outgoing.front());
            ++acknowledged;
            outgoing.pop_front();
            refusals = 0;
            service();
            return;
        }
        if (++refusals <= 16) busError();
        else if (hears()) deliver(outgoing.front());
        at(refusals <= 16 ? 0 : 1e-3, service);
    });
}

void frame(uint32_t id, std::vector<uint8_t> data) {
    outgoing.push_back({id, std::move(data), 0});
    if (!sending) service();
}

void datagram(const std::string& s) {
    if (s.size() <= 7) {
        std::vector<uint8_t> d{3};
        d.insert(d.end(), s.begin(), s.end());
        return frame(dock::RESPONSE_ID, d);
    }
    uint32_t crc = as11::crc32((const uint8_t*)s.data(), s.size());
    std::vector<uint8_t> d{1, uint8_t(crc), uint8_t(crc >> 8), uint8_t(crc >> 16), uint8_t(crc >> 24)};
    d.insert(d.end(), s.begin(), s.begin() + 3);
    frame(dock::RESPONSE_ID, d);
    for (size_t i = 3; i < s.size(); i += 7) {
        d = {uint8_t(i + 7 >= s.size() ? 2 : 0)};
        d.insert(d.end(), s.begin() + i, s.begin() + std::min(s.size(), i + 7));
        frame(dock::RESPONSE_ID, d);
    }
}

std::string iso(uint64_t ms) {
    time_t s = ms / 1000;
    tm t;
    gmtime_r(&s, &t);
    char out[40];
    size_t n = strftime(out, sizeof out, "%Y-%m-%dT%H:%M:%S", &t);
    snprintf(out + n, sizeof out - n, ".%03uZ", unsigned(ms % 1000));
    return out;
}
uint64_t machineMs() { return UTC + clockUs / 1000 + SLOW; }

uint32_t epoch = 0, subscription = 0;  // epoch: retires timers of an earlier power-up or stream
std::string incoming;
double hotUntil = 0;

void report(uint32_t of, uint32_t id, bool power) {
    if (of != epoch || !airsense.on) return;
    std::string head = R"({"jsonrpc":"1.0","method":"StreamData","params":{"streamId":)" + std::to_string(id);
    if (power) {
        std::string plate = now() < hotUntil ? "900" : "10";
        datagram(head + R"(,"startTime":")" + iso(machineMs() - 1000) + R"(","intervalMs":1000,"data":[)"
                 R"({"HumidifierPlateCurrent":[)" + plate + R"(]},{"HeatedTubeCurrent":[0]},{"MotorCurrent":[5]},)"
                 R"({"_APC":[0]},{"_ATC":[0]},{"_PCS":[0]},{"_TCS":[0]},{"HumidifierPlateTemperature":[30]}]}})");
    } else if (airsense.state == "Therapy") {
        // The channels a real one sends, with made-up values.
        static const struct { const char* name; double middle, swing; } channels[] = {
            {"PatientFlow", 0, 0.5}, {"MaskPressure", 9, 0.4}, {"MaskPressure-TwoSecond", 9, 0},
            {"InspiratoryPressure-TwoSecond", 9, 0}, {"ExpiratoryPressure-TwoSecond", 8, 0}, {"Leak", 0.05, 0},
            {"_RR2", 15, 0}, {"_TD2", 0.4, 0}, {"_MV2", 6, 0}, {"SnoreIndex", 0.1, 0},
            {"FlowLimitation", 0.1, 0}, {"HeartRate", NAN, 0}, {"SpO2", NAN, 0}};
        uint64_t start = machineMs() - 200;
        std::string data;
        for (auto& c : channels) {
            data += (data.empty() ? "{\"" : ",{\"") + std::string(c.name) + "\":[";
            for (int i = 0; i < 5; ++i) {
                char value[24];
                snprintf(value, sizeof value, "%.3f", c.middle + c.swing * sin(M_PI / 2 * 0.04 * (start / 40 + i)));
                data += (i ? "," : "") + std::string(isnan(c.middle) ? "null" : value);
            }
            data += "]}";
        }
        datagram(head + R"(,"startTime":")" + iso(start) + R"(","intervalMs":40,"data":[)" + data + "]}}");
    }
    at(power ? 1.0 : 0.2, [=] { report(of, id, power); });
}

std::string defaultAnswer(const std::string& body) {
    JsonDocument d;
    CHECK(!deserializeJson(d, body));
    std::string method = d["method"], head = R"({"jsonrpc":"1.0","id":)" + std::to_string(d["id"].as<uint32_t>()) + R"(,"result":)";
    std::string first = d["params"][0] | "";
    auto valid = [&] {
        std::string s;
        for (JsonVariant id : d["params"]["dataIds"].as<JsonArray>())
            s += (s.empty() ? R"({"dataId":")" : R"(,{"dataId":")") + id.as<std::string>() + R"(","valid":true})";
        return s;
    };
    if (method == "GetVersion") return head + R"({"Model":"invented"}})";
    if (method == "GetDateTime") return head + R"({"dateTime":")" + iso(machineMs()) + R"("}})";
    if (method == "Get" && first == "FGState") return head + R"({"FGState":")" + airsense.state + R"("}})";
    if (method == "Get" && first == "SerialNumber") return head + R"({"SerialNumber":")" + airsense.serial + R"("}})";
    if (method == "SubscribeEvent")
        return head + R"({"subscriptionId":)" + std::to_string(++subscription) + R"(,"dataIds":[)" + valid() + "]}}";
    if (method == "StartStream") {
        // One stream at a time: a new one takes the place of the last.
        uint32_t id = ++airsense.streams, of = ++epoch;
        bool power = d["params"]["reportIntervalMs"] == 1000;
        at(power ? 1.0 : 0.2, [=] { report(of, id, power); });
        return head + R"({"streamId":)" + std::to_string(id) + R"(,"dataIds":[)" + valid() + "]}}";
    }
    fail(__FILE__, __LINE__, "the dock asked for something else: " + body);
}

void hear(const twai_message_t& m) {
    CHECK(m.identifier == dock::REQUEST_ID && !m.extd && !m.rtr && m.data_length_code);
    uint8_t kind = m.data[0];
    if (kind == 1) incoming.assign((const char*)m.data + 5, m.data_length_code - 5);
    else incoming.append((const char*)m.data + 1, m.data_length_code - 1);
    if (kind != 2) return;
    std::string body = incoming;
    requests.push_back(body);
    ++airsense.asked;
    at(0.012, [=] {
        if (!airsense.on) return;
        std::string reply = airsense.answer ? airsense.answer(body) : "-";
        if (reply == "-") reply = defaultAnswer(body);
        if (!reply.empty()) datagram(reply);
    });
}

void notice(const char* what, const std::string& event) {
    if (!airsense.on || !subscription) return;
    datagram(R"({"jsonrpc":"1.0","method":"EventNotification","params":{"subscriptionId":)" + std::to_string(subscription) +
             R"(,"dataId":")" + what + R"(","events":[)" + event + "]}}");
}
}  // namespace

void AirSense::powerUp(double bootSeconds) {
    on = false;
    ++epoch;
    subscription = 0;
    outgoing.clear();
    refusals = 0;
    at(bootSeconds, [this] {
        on = true;
        for (int i = 0; i < 40; ++i) frame(0x796, {'l', 'o', 'g', ' ', uint8_t('0' + i % 10), 13, 10});
        frame(0x2c8, {0});
    });
}
void AirSense::go(const std::string& to) {
    if (state == "Therapy" && to != "Therapy") hotUntil = now() + cooling;
    state = to;
    notice("UsageEvents-TherapyStatusEvents", to == "Therapy" ? R"({"event":"TherapyStart"})" : R"({"event":"TherapyStop"})");
    notice("FGState", R"({"value":")" + to + R"("})");
}
void AirSense::burst(int frames) {
    while (frames--) frame(0x2c8, {0});
}
void AirSense::taken() {
    ++streams;
    ++epoch;
}
void AirSense::event(const std::string& name) {
    notice("TherapyEvents-RespiratoryEvents",
           R"({"event":")" + name + R"(","reportTime":")" + iso(machineMs()) + R"(","durationSeconds":12})");
}
}  // namespace sim

esp_err_t twai_transmit(const twai_message_t* m, TickType_t) {
    if (!installed || can.state != TWAI_STATE_RUNNING) return ESP_ERR_INVALID_STATE;
    CHECK(normal && level[STB] && !pinLatched());
    CHECK(m->flags == TWAI_MSG_FLAG_SS);  // one try, never repeated by the chip
    CHECK(!can.msgs_to_tx);
    can.msgs_to_tx = 1;
    offered = *m;
    waiting = true;
    if (!sending) service();
    return ESP_OK;
}

// ---------------------------------------------------------------- card

bool SimSd::begin(int cs, SimSpi&, uint32_t, const char*, int, bool format) {
    CHECK(cs == 1 && !format && !level[POWER]);
    ++card.mounts;
    return mounted = card.present && card.usable;
}
void SimSd::end() { mounted = false; }
uint64_t SimSd::totalBytes() { return 32000000000; }
uint64_t SimSd::usedBytes() { return 1000000; }

namespace sim {
namespace {
std::map<int, std::string> descriptors;
int lastDescriptor = 2;
bool works() {
    if (mounted && card.present && !card.failWrites) return true;
    errno = EIO;
    return false;
}
}  // namespace
int open(const char* path, int flags, int) {
    if (!works()) return -1;
    if (card.files.count(path)) { errno = EEXIST; return -1; }
    CHECK(flags & O_EXCL);
    card.files[path];
    descriptors[++lastDescriptor] = path;
    return lastDescriptor;
}
ssize_t write(int fd, const void* data, size_t n) {
    CHECK(descriptors.count(fd));
    if (!works()) return -1;
    card.files[descriptors[fd]].append((const char*)data, n);
    return n;
}
int fsync(int fd) {
    CHECK(descriptors.count(fd));
    if (card.hang) {
        double s = card.hang;
        card.hang = 0;
        block(uint64_t(s * 1e6));
    }
    if (!works()) return -1;
    card.synced[descriptors[fd]] = card.files[descriptors[fd]];
    return 0;
}
int close(int fd) {
    CHECK(descriptors.erase(fd));
    return 0;
}
int mkdir(const char*, int) {
    if (!works()) return -1;
    errno = EEXIST;
    return -1;
}
// What a power cut now would leave, or everything written so far.
std::vector<std::string> bodies(const char* tag, bool all) {
    std::vector<std::string> out;
    for (auto& f : all ? card.files : card.synced) {
        const std::string& s = f.second;
        for (size_t at = 0; at + 8 <= s.size();) {
            uint32_t n, crc;
            memcpy(&n, &s[at], 4);
            memcpy(&crc, &s[at + 4], 4);
            CHECK(at + 8 + n <= s.size() && as11::crc32((const uint8_t*)&s[at + 8], n) == crc);
            if (!s.compare(at + 8, 4, tag)) out.push_back(s.substr(at + 12, n - 4));
            at += 8 + n;
        }
    }
    return out;
}
}  // namespace sim

// ---------------------------------------------------------------- Wi-Fi

namespace {
void (*onTime)(timeval*) = nullptr;
uint32_t associations = 0;
}
esp_err_t esp_wifi_init(const wifi_init_config_t*) { CHECK(!wifi.inited); wifi.inited = true; wifi.power = 80; return ESP_OK; }
esp_err_t esp_wifi_deinit() { CHECK(wifi.inited && !wifi.started); wifi.inited = false; wifi.mode = 0; return ESP_OK; }
esp_err_t esp_wifi_set_storage(int where) { CHECK(where == WIFI_STORAGE_RAM); return ESP_OK; }
esp_err_t esp_wifi_set_mode(wifi_mode_t m) { wifi.mode = m; return ESP_OK; }
esp_err_t esp_wifi_set_config(wifi_interface_t i, wifi_config_t* c) {
    CHECK((i == WIFI_IF_AP) == (wifi.mode == WIFI_MODE_AP));
    auto text = [](const uint8_t* p, size_t n) { return std::string((const char*)p, strnlen((const char*)p, n)); };
    wifi.ssid = i == WIFI_IF_AP ? text(c->ap.ssid, 32) : text(c->sta.ssid, 32);
    wifi.password = i == WIFI_IF_AP ? text(c->ap.password, 64) : text(c->sta.password, 64);
    CHECK((i == WIFI_IF_AP ? c->ap.authmode : c->sta.threshold.authmode) == WIFI_AUTH_WPA2_PSK);
    return ESP_OK;
}
esp_err_t esp_wifi_start() { CHECK(wifi.inited); wifi.started = true; return ESP_OK; }
esp_err_t esp_wifi_stop() {
    if (wifi.stuck) return ESP_FAIL;
    wifi.started = wifi.up = false;
    ++associations;
    return ESP_OK;
}
esp_err_t esp_wifi_set_max_tx_power(int8_t p) { CHECK(wifi.started); wifi.power = p; return ESP_OK; }
esp_err_t esp_wifi_get_max_tx_power(int8_t* p) { *p = wifi.power; return ESP_OK; }
esp_err_t esp_wifi_connect() {
    CHECK(wifi.started && wifi.mode == WIFI_MODE_STA && wifi.power <= 28);
    wifi.joins.push_back(wifi.ssid);
    auto n = wifi.around.find(wifi.ssid);
    if (n != wifi.around.end() && n->second == wifi.password)
        at(2, [mine = associations] { if (mine == associations && wifi.started) wifi.up = true; });
    return ESP_OK;
}
esp_err_t esp_netif_init() { return ESP_OK; }
esp_err_t esp_event_loop_create_default() { return ESP_OK; }
esp_netif_t* esp_netif_create_default_wifi_sta() { static esp_netif_t n; return &n; }
esp_netif_t* esp_netif_create_default_wifi_ap() { static esp_netif_t n; return &n; }
esp_err_t esp_netif_set_hostname(esp_netif_t*, const char*) { return ESP_OK; }
bool esp_netif_is_netif_up(esp_netif_t*) { return wifi.up; }
esp_err_t esp_netif_get_ip_info(esp_netif_t*, esp_netif_ip_info_t* i) { i->ip.addr = wifi.up ? 1 : 0; return ESP_OK; }
void sntp_set_time_sync_notification_cb(void (*cb)(timeval*)) { onTime = cb; }
void configTime(long, int, const char*, const char*) {
    at(1, [] { if (wifi.up && wifi.internet) onTime(nullptr); });
}
int simTimeOfDay(timeval* tv) {
    uint64_t ms = sim::UTC + clockUs / 1000;
    tv->tv_sec = ms / 1000;
    tv->tv_usec = ms % 1000 * 1000;
    return 0;
}
namespace push {
// The real one also sends the card's files, which needs a real file system.
bool begin() {
    if (sim::noServer) return false;
    sim::pushing = true;
    sim::spawn("push", [] { for (;;) { delay(1000); dock::report::send(); } }, 1);
    return true;
}
Status status() { return {"", 0, 0, 0, sim::uploadFails}; }
}

struct SimClient { esp_http_client_config_t config; std::string url, token, body; int status = 0; };
extern "C" esp_err_t esp_crt_bundle_attach(void*) { return ESP_OK; }
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* c) {
    CHECK(c->method == HTTP_METHOD_POST && c->disable_auto_redirect && c->crt_bundle_attach && c->timeout_ms <= 10000);
    return new SimClient{*c};
}
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t h) { delete h; return ESP_OK; }
esp_err_t esp_http_client_set_header(esp_http_client_handle_t h, const char* name, const char* value) {
    CHECK(!strcmp(name, "Authorization"));
    h->token = value;
    return ESP_OK;
}
esp_err_t esp_http_client_set_url(esp_http_client_handle_t h, const char* url) { h->url = url; return ESP_OK; }
esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t h, const char* data, int size) {
    h->body.assign(data ? data : "", size);
    return ESP_OK;
}
int esp_http_client_get_status_code(esp_http_client_handle_t h) { return h->status; }
esp_err_t esp_http_client_perform(esp_http_client_handle_t h) {
    CHECK(wifi.up && h->token == "Bearer sim-token");
    ++cloud.requests;
    uint32_t association = associations;
    delay(cloud.up ? cloud.takes * 1000 : h->config.timeout_ms);
    if (!cloud.up || association != associations || !wifi.up) return ESP_FAIL;
    // As Sleep.Api does it: append at the size it has, and always say the size.
    const std::string base = "https://sleep.example/api/recorder/sim-dock/files/";
    size_t query = h->url.find("?offset=");
    CHECK(!h->url.compare(0, base.size(), base) && query == base.size() + 17);
    std::string name = h->url.substr(base.size(), 17);
    CHECK(name.substr(8, 1) == "-" && name.substr(13) == ".log");
    std::string answer = "{}";
    h->status = cloud.refuses;
    if (!h->status) {
        std::string& file = cloud.files[name];
        bool fits = h->body.empty() || strtoul(h->url.c_str() + query + 8, nullptr, 10) == file.size();
        if (fits) file += h->body;
        h->status = fits ? 200 : 409;
        answer = "{\"size\":" + std::to_string(file.size()) + "}";
        if (!h->body.empty() && cloud.loseAnswer) { cloud.loseAnswer = false; return ESP_FAIL; }
    }
    esp_http_client_event_t e{HTTP_EVENT_ON_DATA, &answer[0], (int)answer.size()};
    return h->config.event_handler(&e);
}
namespace sim {
std::vector<std::string> reports() {
    std::vector<std::string> out;
    for (auto& f : cloud.files) {
        const std::string& s = f.second;
        uint32_t n, crc;
        if (s.empty()) continue;
        CHECK(s.size() > 12 && s.size() <= 1024);
        memcpy(&n, &s[0], 4);
        memcpy(&crc, &s[4], 4);
        CHECK(8 + n == s.size() && as11::crc32((const uint8_t*)&s[8], n) == crc && !s.compare(8, 4, "STAT"));
        out.push_back(s.substr(12));
    }
    return out;
}
}

bool Preferences::begin(const char* space, bool readOnly) {
    CHECK(!strcmp(space, "dock-wifi"));
    readOnly_ = readOnly;
    return true;
}
bool Preferences::isKey(const char* key) { return nvs.count(key); }
size_t Preferences::getBytes(const char* key, void* out, size_t size) {
    if (!nvs.count(key) || nvs[key].size() > size) return 0;
    memcpy(out, nvs[key].data(), nvs[key].size());
    return nvs[key].size();
}
size_t Preferences::putBytes(const char* key, const void* data, size_t size) {
    CHECK(!readOnly_);
    nvs[key].assign((const char*)data, size);
    return size;
}

struct SimServer { std::vector<httpd_uri_t> routes; };
namespace {
SimServer* server = nullptr;
struct Exchange {
    std::map<std::string, std::string> headers, replied;
    std::string body, answer;
    size_t read = 0;
    int status = 0;
};
Exchange& of(httpd_req_t* r) { return *static_cast<Exchange*>(r->sim); }
}
esp_err_t httpd_start(httpd_handle_t* out, const httpd_config_t*) { CHECK(!server); *out = server = new SimServer; return ESP_OK; }
esp_err_t httpd_stop(httpd_handle_t h) { CHECK(h == server); delete server; server = nullptr; return ESP_OK; }
esp_err_t httpd_register_uri_handler(httpd_handle_t h, const httpd_uri_t* r) { h->routes.push_back(*r); return ESP_OK; }
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t* r, const char* name, char* out, size_t size) {
    auto h = of(r).headers.find(name);
    if (h == of(r).headers.end() || h->second.size() >= size) return ESP_FAIL;
    strcpy(out, h->second.c_str());
    return ESP_OK;
}
int httpd_req_recv(httpd_req_t* r, char* out, size_t size) {
    size_t n = std::min({size, of(r).body.size() - of(r).read, size_t(20)});  // in pieces
    memcpy(out, of(r).body.data() + of(r).read, n);
    of(r).read += n;
    return n;
}
esp_err_t httpd_resp_set_hdr(httpd_req_t* r, const char* k, const char* v) { of(r).replied[k] = v; return ESP_OK; }
esp_err_t httpd_resp_set_type(httpd_req_t*, const char*) { return ESP_OK; }
esp_err_t httpd_resp_set_status(httpd_req_t* r, const char* s) { of(r).status = atoi(s); return ESP_OK; }
esp_err_t httpd_resp_sendstr(httpd_req_t* r, const char* s) {
    if (!of(r).status) of(r).status = 200;
    CHECK(of(r).replied["Cache-Control"] == "no-store");
    of(r).answer = s;
    return ESP_OK;
}
esp_err_t httpd_resp_send_err(httpd_req_t* r, httpd_err_code_t code, const char* s) {
    of(r).status = code;
    of(r).answer = s;
    return ESP_FAIL;
}

namespace sim {
Answer http(const char* method, const char* path, const std::string& body, const char* host, const char* origin,
            const char* type) {
    if (!server) return {ESP_FAIL, 0, "", false};
    int kind = strcmp(method, "GET") ? HTTP_POST : HTTP_GET;
    for (auto& r : server->routes) {
        if (r.method != kind || strcmp(r.uri, path)) continue;
        Exchange x;
        x.headers = {{"Host", host}, {"Origin", origin}, {"Content-Type", type}};
        x.body = body;
        httpd_req_t req{kind, path, body.size(), &x};
        esp_err_t result = ESP_FAIL;
        bool done = false;
        auto handler = r.handler;
        spawn("httpd", [&] { result = handler(&req); done = true; }, 2);
        CHECK(until([&] { return done; }, 5));
        return {result, x.status, x.answer, true};
    }
    return {ESP_FAIL, 404, "", true};
}
}  // namespace sim
