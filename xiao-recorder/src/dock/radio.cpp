#include "radio.h"

#include <Arduino.h>
#include <esp_event.h>
#include <esp_netif.h>
#include <atomic>
#include <esp_sntp.h>
#include <esp_wifi.h>
#include "dock_config.h"
#include "dock_policy.h"
#include "ntp.h"
#include "push.h"
#include "portal.h"

namespace ntp {
namespace {
std::atomic<bool> valid{false};
}
void begin() {
    sntp_set_time_sync_notification_cb([](timeval*) { valid.store(true); });
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
}
bool synced() { return valid.load(); }
uint64_t utcMs() {
    timeval tv;
    gettimeofday(&tv, nullptr);
    return tv.tv_sec * 1000ULL + tv.tv_usec / 1000;
}
}  // namespace ntp

namespace dock {
namespace radio {
namespace {

std::atomic<uint32_t> refreshed{0};
std::atomic<bool> allowed{false}, pushing{false}, reporting{false}, connected{false};
TaskHandle_t worker = nullptr;

bool live() {
    // Read before the clock: a renewal in between would look like the future.
    uint32_t at = refreshed.load();
    return allowed.load() && millis() - at < 100;
}

#ifdef DOCK_DUMMY_BUS
bool sender = false;
constexpr char setupName[] = HOSTNAME "-setup";
constexpr bool setupEnabled = sizeof(SETUP_PASSWORD) >= 9 && sizeof(SETUP_PASSWORD) <= 64 &&
                              sizeof(setupName) <= 33;
std::atomic<bool> setupOnly{false};
std::atomic<uint32_t> requested{0}, servingSince{0};

bool capped() {
    int8_t cap = 0;
    return esp_wifi_set_max_tx_power(RadioPolicy::TX_QUARTER_DBM) == ESP_OK &&
           esp_wifi_get_max_tx_power(&cap) == ESP_OK && cap > 0 && cap <= RadioPolicy::TX_QUARTER_DBM;
}

// Own the driver directly. The Arduino STA event handler can retry a
// failed join once even with auto-reconnect disabled.
esp_netif_t* station = nullptr;
bool initialized = false, started = false;

bool startDriver(wifi_mode_t mode, wifi_interface_t iface, wifi_config_t& config) {
    if (!live()) return false;
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&init) != ESP_OK) return false;
    initialized = true;
    if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK ||
        esp_wifi_set_mode(mode) != ESP_OK || esp_wifi_set_config(iface, &config) != ESP_OK ||
        !live() || esp_wifi_start() != ESP_OK) return false;
    started = true;
    return capped() && live();
}

bool stopDriver() {
    if (started && esp_wifi_stop() != ESP_OK) return false;
    started = false;
    if (initialized && esp_wifi_deinit() != ESP_OK) return false;
    initialized = false;
    return true;
}

bool join(const char* name, const char* password) {
    wifi_config_t config{};
    size_t n = strlen(name), len = strlen(password);
    if (!n || n > sizeof config.sta.ssid || len > sizeof config.sta.password) return false;
    memcpy(config.sta.ssid, name, n);
    memcpy(config.sta.password, password, len);
    config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    return startDriver(WIFI_MODE_STA, WIFI_IF_STA, config) && !requested.load() &&
           esp_wifi_connect() == ESP_OK;
}

bool startAP() {
    wifi_config_t config{};
    if (!setupEnabled || strlen(SETUP_PASSWORD) < 8) return false;
    memcpy(config.ap.ssid, setupName, sizeof(setupName) - 1);
    config.ap.ssid_len = sizeof(setupName) - 1;
    memcpy(config.ap.password, SETUP_PASSWORD, sizeof(SETUP_PASSWORD));
    config.ap.channel = 1;
    config.ap.max_connection = 1;
    config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    config.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
    return startDriver(WIFI_MODE_AP, WIFI_IF_AP, config) && requested.load() && portal::start();
}

// Sole radio owner. HTTP handlers run on their own task. Never wait for
// an HTTP client or reload credentials until the driver has stopped.
void task(void*) {
    Networks networks{};
    if (setupEnabled) portal::load(networks);
    JoinOrder order;
    bool active = false, stopping = false, report = false, rest = false;
    uint32_t session = 0;
    for (;;) {
        // A report can follow standby before this task has seen a pause.
        bool now = live() && reporting.load();
        if (now && !report) rest = true;
        report = now;
        const Network* n = nullptr;
        uint32_t wanted = requested.load();
        if (wanted && (!setupOpen(wanted, live(), millis()) ||
                       (session && portal::finished()))) {
            requested.compare_exchange_strong(wanted, 0);
            wanted = 0;
        }
        if (active && (!live() || session != wanted ||
                       (!session && !connected.load() && millis() - order.tried > 20000)))
            stopping = true;
        if (stopping) {
            connected.store(false);
            servingSince.store(0);
            if (stopDriver()) {
                active = stopping = false;
                if (session) {
                    portal::stop();
                    portal::load(networks);
                    session = 0;
                    order = {};
                }
            }
        } else if (!active && (rest || !live())) {
            order.rest();
            rest = false;
        } else if (!active) {
            if (wanted) {
                active = true;
                session = wanted;
                if (startAP()) servingSince.store(session);
                else {
                    requested.compare_exchange_strong(wanted, 0);
                    stopping = true;
                }
            } else if (order.take(networks, WIFI_SSID, setupOnly.load(), millis(), n)) {
                active = true;
                stopping = !join(n ? n->ssid : WIFI_SSID, n ? n->password : WIFI_PASSWORD);
            }
        } else if (active && !session) {
            esp_netif_ip_info_t info{};
            bool up = esp_netif_is_netif_up(station) &&
                      esp_netif_get_ip_info(station, &info) == ESP_OK && info.ip.addr;
            if (up && !connected.load()) {
                order.joined();
                ntp::begin();
            }
            connected.store(up);
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
    }
}
#endif

}  // namespace

void revoke() {
#ifdef DOCK_DUMMY_BUS
    requested.store(0);
#endif
    pushing.store(false);
    reporting.store(false);
    if (allowed.exchange(false) && worker) xTaskNotifyGive(worker);
}

void permit(bool join, bool upload, bool report) {
    if (!join && !report) return revoke();
#ifdef DOCK_DUMMY_BUS
    if (!join) requested.store(0);  // setup is for standby only
#endif
    refreshed.store(millis());
    pushing.store(join && upload && !report);
    reporting.store(report);
    allowed.store(true);
}

bool canUpload() {
#ifdef DOCK_DUMMY_BUS
    if (setupOnly.load() || requested.load()) return false;
#endif
    return live() && pushing.load() && connected.load() && ntp::synced();
}

bool canReport() {
#ifdef DOCK_DUMMY_BUS
    if (setupOnly.load() || requested.load()) return false;
#endif
    return live() && reporting.load() && connected.load() && ntp::synced();
}

#ifdef DOCK_DUMMY_BUS
bool setupAvailable() { return worker && setupEnabled; }

// One-way for this boot. Never let an expired portal fall through to
// station mode, even if credentials were just saved.
void travelSetup(bool open, bool cancel) {
    if (!worker || !setupEnabled) return;
    setupOnly.store(true);
    if (cancel || (!open && !requested.load())) return revoke();
    permit(true, false, false);
    if (open && !requested.load()) {
        requested.store(setupTap(0, true, millis()));
        xTaskNotifyGive(worker);
    }
}

void toggleSetup() {
    if (!worker || !setupEnabled) return;
    requested.store(setupTap(requested.load(), live(), millis()));
    xTaskNotifyGive(worker);
}

bool serving() {
    uint32_t session = servingSince.load();
    return session == requested.load() && setupOpen(session, live(), millis());
}

bool startTask() {
    if (!*WIFI_SSID && !setupEnabled) return true;
    if (esp_netif_init() != ESP_OK || esp_event_loop_create_default() != ESP_OK) return false;
    station = esp_netif_create_default_wifi_sta();
    if (!station || esp_netif_set_hostname(station, HOSTNAME) != ESP_OK ||
        (setupEnabled && !esp_netif_create_default_wifi_ap())) return false;
    if (xTaskCreatePinnedToCore(task, "dock-wifi", 6144, nullptr, 6, &worker, 1) != pdPASS)
        return false;
    sender = push::begin();
    return true;
}

bool sends() { return sender; }

#endif

}  // namespace radio
}  // namespace dock
