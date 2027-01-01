#include "gate.h"

#include <Arduino.h>
#include <driver/pcnt.h>
#include <driver/twai.h>
#include <esp_rom_gpio.h>
#include <esp_timer.h>
#include <soc/gpio_sig_map.h>
#include <soc/gpio_struct.h>
#include "dock_policy.h"

namespace dock {
namespace {

// JP2 (WAKE) connects SEND_EN to SEND_G. Its position cannot be read.
// All links ship bridged. Verify TP4 before plugging in the CAN lead.
constexpr gpio_num_t SEND = GPIO_NUM_3, RX = GPIO_NUM_5, TX = GPIO_NUM_6;
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> tripped{false}, enabled{false};
std::atomic<const char*> why{nullptr};
std::atomic<uint32_t> held{0};

#if defined(DOCK_LISTEN_ONLY) || defined(DOCK_DUMMY_BUS)
#ifdef DOCK_DUMMY_BUS
std::atomic<bool> acknowledged{false};
#endif
// One bus error is not a fault: CAN repeats the frame and the controller
// counts it. Errors that add up reach the warning level, and that is one.
constexpr uint32_t FAULTS = TWAI_ALERT_BUS_OFF | TWAI_ALERT_TX_FAILED |
                            TWAI_ALERT_ABOVE_ERR_WARN | TWAI_ALERT_ERR_PASS |
                            TWAI_ALERT_RX_QUEUE_FULL | TWAI_ALERT_RX_FIFO_OVERRUN |
                            TWAI_ALERT_PERIPH_RESET | TWAI_ALERT_TX_RETRIED;

bool routeOk(bool normal) {
    const auto& route = GPIO.func_out_sel_cfg[TX];
    return !route.inv_sel && !route.oen_inv_sel &&
           route.func_sel == (normal ? TWAI_TX_IDX : SIG_GPIO_OUT_IDX);
}

bool wake() {
    // A concurrent stop wins even during the listen-to-normal changeover.
    portENTER_CRITICAL(&lock);
    bool ok = !tripped.load() && gpio_set_level(SEND, 1) == ESP_OK;
    portEXIT_CRITICAL(&lock);
    // TI tMODE max 30 us. No interpretation of standby wake flags.
    delayMicroseconds(100);
    return ok && !tripped.load() && gpio_get_level(SEND);
}

// Null when the controller is well, or what is wrong with it. A frame that
// failed is for its sender to judge: losing arbitration also counts as one.
const char* trouble(twai_status_info_t& s, bool observing = false) {
    if (twai_get_status_info(&s) != ESP_OK) return "controller";
    if (s.state == TWAI_STATE_BUS_OFF) return "bus-off";
    if (s.state != TWAI_STATE_RUNNING) return "controller";
    if (observing) return nullptr;
    if (s.rx_missed_count || s.rx_overrun_count) return "receive-loss";
    if (s.tx_error_counter >= 96 || s.rx_error_counter >= 96) return "bus-errors";
    return nullptr;
}
#endif

}  // namespace

void GateDriver::standby() {
    gpio_set_level(SEND, 0);
    gpio_config_t output = {};
    output.pin_bit_mask = 1ULL << SEND;
    output.mode = GPIO_MODE_INPUT_OUTPUT;
    if (gpio_config(&output) != ESP_OK || gpio_get_level(SEND)) tripped.store(true);
}

void GateDriver::trip(const char* reason) {
    portENTER_CRITICAL(&lock);
    gpio_set_level(SEND, 0);
    if (!why.load()) why.store(reason);
    tripped.store(true);
    enabled.store(false);
    portEXIT_CRITICAL(&lock);
}

const char* GateDriver::reason() {
    const char* s = why.load();
    return s ? s : "none";
}

bool GateDriver::armed() {
#ifdef DOCK_DUMMY_BUS
    return enabled.load() && !tripped.load() && gpio_get_level(SEND);
#else
    return false;
#endif
}

bool GateDriver::asleep() { return tripped.load() && !gpio_get_level(SEND); }

uint32_t GateDriver::backlog() { return held.load(); }

#if defined(DOCK_LISTEN_ONLY) || defined(DOCK_DUMMY_BUS)
bool GateDriver::install(bool normal) {
    // As built, IO6 is wired to TXD. Put U3 to sleep before the driver
    // touches the pin matrix. There is no STB/jumper feedback.
    running_ = false;
    standby();
    delayMicroseconds(100);
    if (tripped.load() || gpio_get_level(SEND)) return false;
    if (installed_) {
        if (twai_stop() != ESP_OK || twai_driver_uninstall() != ESP_OK) return false;
        installed_ = false;
    }
    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(TX, RX, TWAI_MODE_LISTEN_ONLY);
#ifdef DOCK_DUMMY_BUS
    if (normal) g.mode = TWAI_MODE_NORMAL;
#else
    if (normal) return false;
#endif
    g.rx_queue_len = RX_DEPTH;
    g.tx_queue_len = 0;
    g.alerts_enabled = FAULTS | TWAI_ALERT_TX_SUCCESS;
    twai_timing_config_t timing = TWAI_TIMING_CONFIG_1MBITS();
    twai_filter_config_t filter = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    if (twai_driver_install(&g, &timing, &filter) != ESP_OK) return false;
    installed_ = true;
    if (!normal) {
        // IDF 4.4.7 here lacks the S3 listen-only erratum workaround.
        // Route IO6 from a high GPIO latch even if TWAI emits an error bit.
        if (gpio_set_level(TX, 1) != ESP_OK) return false;
        esp_rom_gpio_connect_out_signal(TX, SIG_GPIO_OUT_IDX, false, false);
    }
    if (gpio_set_direction(TX, GPIO_MODE_INPUT_OUTPUT) != ESP_OK ||
        !routeOk(normal) || !gpio_get_level(TX) || !wake()) return false;
    // TWAI is stopped throughout standby and settling. Discard all earlier
    // RX edges before starting the observation window.
    if (pcnt_counter_clear(PCNT_UNIT_0) != ESP_OK ||
        twai_start() != ESP_OK || tripped.load()) return false;
    twai_status_info_t s;
    if (trouble(s) || s.msgs_to_tx || !routeOk(normal)) return false;
    running_ = true;
    normal_ = normal;
    checked_ = millis();
    if (normal) normalAt_ = checked_;
    else qualification_.start(checked_, 0, !gpio_get_level(RX));
    return true;
}

bool GateDriver::listen() {
    pcnt_config_t edges = {};
    edges.pulse_gpio_num = RX;
    edges.ctrl_gpio_num = PCNT_PIN_NOT_USED;
    edges.pos_mode = PCNT_COUNT_INC;
    edges.neg_mode = PCNT_COUNT_DIS;
    edges.lctrl_mode = edges.hctrl_mode = PCNT_MODE_KEEP;
    edges.counter_h_lim = INT16_MAX;
    edges.counter_l_lim = -1;
    edges.unit = PCNT_UNIT_0;
    edges.channel = PCNT_CHANNEL_0;
    return (pcnt_unit_config(&edges) == ESP_OK && pcnt_counter_resume(PCNT_UNIT_0) == ESP_OK &&
            install(false)) || fault("start");
}

bool GateDriver::fault(const char* reason) {
    trip(reason);
    return false;
}

BusExit GateDriver::stop() {
    trip("stopped");
    BusExit result = BusExit::Fault;
#ifdef DOCK_DUMMY_BUS
    // Snapshot before twai_stop clears the controller state. A late boot
    // with an unplugged lead may already have tried one single-shot frame.
    twai_status_info_t s{};
    int16_t edges;
    if (running_ && qualification_.silent() && !received_ && !acknowledged.load() &&
        !gpio_get_level(SEND) && routeOk(normal_) && gpio_get_level(TX) &&
        twai_get_status_info(&s) == ESP_OK && s.state == TWAI_STATE_RUNNING &&
        !s.msgs_to_rx && !s.msgs_to_tx && !s.rx_missed_count && !s.rx_overrun_count &&
        !s.rx_error_counter && s.tx_error_counter < 96 && !s.arb_lost_count) {
        if (normal_ && s.tx_failed_count == 1 && s.bus_error_count <= 1)
            result = BusExit::FirstProbeFailed;
        else if (!s.tx_failed_count && !s.bus_error_count &&
                 pcnt_get_counter_value(PCNT_UNIT_0, &edges) == ESP_OK && !edges)
            result = BusExit::Silent;
    }
#endif
    if (!installed_ || twai_stop() != ESP_OK) return BusExit::Fault;
    return result;
}

bool GateDriver::poll(Drain& drain, uint32_t& damage) {
    if (tripped.load() || !gpio_get_level(SEND)) return fault("gate");
    twai_message_t raw;
    esp_err_t result = twai_receive(&raw, pdMS_TO_TICKS(1));
    if (result == ESP_OK) received_ = true;
    if (tripped.load()) return false;
    if (result != ESP_OK && result != ESP_ERR_TIMEOUT) return fault("controller");
    uint32_t now = millis();
    Frame f = {};
    if (result == ESP_OK) {
        f.id = raw.identifier;
        f.dlc = raw.data_length_code;
        f.extended = raw.extd;
        f.remote = raw.rtr;
        memcpy(f.data, raw.data, sizeof f.data);
    }
    int16_t edges;
    bool low = !gpio_get_level(RX);
    if (pcnt_get_counter_value(PCNT_UNIT_0, &edges) != ESP_OK) return fault("controller");
    // While only listening, a held line is not ours and just isn't a quiet bus.
    if (monitor_.stuck(low, edges, esp_timer_get_time()) && normal_) return fault("stuck-dominant");
    if (!gpio_get_level(SEND) || !routeOk(normal_) || (!normal_ && !gpio_get_level(TX))) return fault("gate");

    if (now != checked_ || !normal_ || !armed()) {
        twai_status_info_t s;
#ifdef DOCK_DUMMY_BUS
        const char* problem = trouble(s, !normal_);
#else
        const char* problem = trouble(s);
#endif
        if (problem) return fault(problem);
        damage = drain.malformed + drain.crcErrors + s.bus_error_count;
        held.store(s.msgs_to_rx);
        checked_ = now;
#ifdef DOCK_DUMMY_BUS
        if (!armed()) {
            // Before discovery the RX task owns alerts. Once enabled the
            // single-shot sender owns them so TX completion cannot be stolen.
            uint32_t alerts = 0;
            esp_err_t read = twai_read_alerts(&alerts, 0);
            if (read != ESP_OK && read != ESP_ERR_TIMEOUT) return fault("controller");
            if (normal_ && (alerts & FAULTS)) return fault("bus-errors");
        }
        if (!normal_) {
            // Nothing heard so far is a fault, but it isn't a quiet bus either.
            uint32_t count = s.bus_error_count + s.rx_missed_count + s.rx_overrun_count;
            bool errors = count != errors_;
            errors_ = count;
            if (qualification_.observe(now, edges, low, errors, result == ESP_OK ? &f : nullptr) && !install(true))
                return fault("start");
            // The frame was not acknowledged, so the AirSense repeats it.
            return true;
        }
#endif
    }
    if (result == ESP_OK) {
        if (!normal_ || armed() || f.id != RESPONSE_ID) drain.receive(f, now);
        if (drain.overflow()) return fault("receive-loss");
    }
#ifdef DOCK_DUMMY_BUS
    if (normal_ && !armed() && qualification_.discoveryReady(now - normalAt_, drain.sawBoot()))
        enabled.store(true);
#endif
    return true;
}
#endif

#ifdef DOCK_DUMMY_BUS
namespace {
// Lower IDs go first on CAN. A frame that loses never got onto the bus, and
// the chip does not repeat a single-shot frame, so offer it again. The longest
// burst seen from the AirSense takes about 12 ms. Any other failure is final.
constexpr int MAX_LOSSES = 30;  // in one request, 1 to 2 ms each

bool sendFrame(const twai_message_t& tx, int& losses) {
    do {
        twai_status_info_t before, after;
        uint32_t alerts = 0;
        // Clear an alert raised since the last frame: it isn't about this one.
        twai_read_alerts(&alerts, 0);
        if ((alerts & FAULTS) || twai_get_status_info(&before) != ESP_OK ||
            twai_transmit(&tx, 0) != ESP_OK) return false;
        uint32_t offered = millis();
        do {
            // Look once more even when this task was held up for longer.
            uint32_t waited = millis() - offered;
            if (twai_read_alerts(&alerts, pdMS_TO_TICKS(waited < 20 ? 20 - waited : 0)) != ESP_OK ||
                (alerts & FAULTS & ~TWAI_ALERT_TX_FAILED)) return false;
        } while (!(alerts & (TWAI_ALERT_TX_SUCCESS | TWAI_ALERT_TX_FAILED)));
        if (!(alerts & TWAI_ALERT_TX_FAILED)) return true;
        // At least 1 ms, so the frame that won is over and its errors counted.
        delay(2);
        if (trouble(after) || after.arb_lost_count != before.arb_lost_count + 1 ||
            after.bus_error_count != before.bus_error_count) return false;
    } while (GateDriver::armed() && ++losses < MAX_LOSSES);
    return false;
}
}  // namespace
#endif

bool GateDriver::request(Read op, uint32_t id) {
#ifdef DOCK_DUMMY_BUS
    if (!armed()) return false;
    static int losses;  // one sender, one request at a time
    losses = 0;
    return sendRead(op, id, [](const Frame& f) {
        if (!armed() || f.id != REQUEST_ID || f.extended || f.remote || !f.dlc || f.dlc > 8)
            return false;
        twai_message_t tx = {};
        tx.identifier = REQUEST_ID;
        tx.flags = TWAI_MSG_FLAG_SS;
        tx.data_length_code = f.dlc;
        memcpy(tx.data, f.data, f.dlc);
        if (!sendFrame(tx, losses) || !armed()) {
            trip("send-failed");
            return false;
        }
        acknowledged.store(true);
        return true;
    });
#else
    return false;
#endif
}

}  // namespace dock

void initVariant() {
    dock::GateDriver::standby();
}
