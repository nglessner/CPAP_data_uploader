#include "report.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <esp_http_client.h>

#include <algorithm>
#include <atomic>

#include "as11_push.h"
#include "dock_config.h"
#include "frame.h"
#include "radio.h"

// ESP-IDF's public authorities. Arduino has a header of the same name without it.
extern "C" esp_err_t esp_crt_bundle_attach(void* conf);

namespace dock {
namespace report {
namespace {

constexpr int TIMEOUT_MS = 10000;

// Each side only touches the buffers in its own phase.
enum class Phase { Empty, Offered, Sending, Taken };
std::atomic<Phase> phase{Phase::Empty};
uint8_t record[1024];
size_t size;
char url[192];
char reply[128];
size_t replied;

esp_err_t onEvent(esp_http_client_event_t* e) {
    if (e->event_id == HTTP_EVENT_ON_DATA) {
        size_t n = std::min((size_t)e->data_len, sizeof reply - replied);
        memcpy(reply + replied, e->data, n);
        replied += n;
    }
    return ESP_OK;
}

as11::Answer post(esp_http_client_handle_t client, uint32_t offset, size_t n) {
    if (!radio::canReport()) return {0, 0};
    std::string to = url + std::to_string(offset);
    esp_http_client_set_url(client, to.c_str());
    esp_http_client_set_post_field(client, n ? (const char*)record + offset : nullptr, n);
    replied = 0;
    if (esp_http_client_perform(client) != ESP_OK) return {0, 0};
    int status = esp_http_client_get_status_code(client);
    JsonDocument d;
    if (deserializeJson(d, reply, replied) || !d["size"].is<uint32_t>()) return {status == 200 ? 0 : status, 0};
    return {status, d["size"]};
}

bool sendRecord() {
    esp_http_client_config_t config = {};
    config.url = SLEEP_URL;
    config.method = HTTP_METHOD_POST;
    config.timeout_ms = TIMEOUT_MS;
    config.disable_auto_redirect = true;    // it would carry the token along
    config.event_handler = onEvent;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return false;
    esp_http_client_set_header(client, "Authorization", "Bearer " SLEEP_TOKEN);
    bool ok = as11::pushFile(size, [](uint32_t from) { return size - from; },
                             [&](uint32_t offset, size_t n) { return post(client, offset, n); });
    esp_http_client_cleanup(client);
    return ok;
}

}  // namespace

bool offer(const char* boot, unsigned number, const std::string& stat) {
    Phase was = phase.load();
    if (was == Phase::Sending || !phase.compare_exchange_strong(was, Phase::Empty)) return false;
    uint32_t length = 4 + stat.size();
    if (8 + length > sizeof record) return true;  // can't happen, and never fits later
    memcpy(record, &length, 4);
    memcpy(record + 8, "STAT", 4);
    memcpy(record + 12, stat.data(), stat.size());
    uint32_t crc = as11::crc32(record + 8, length);
    memcpy(record + 4, &crc, 4);
    size = 8 + length;
    snprintf(url, sizeof url, SLEEP_URL "/api/recorder/" HOSTNAME "/files/%s-%04u.log?offset=", boot, number);
    phase.store(Phase::Offered);
    return true;
}

bool taken() {
    Phase was = Phase::Taken;
    return phase.compare_exchange_strong(was, Phase::Empty);
}

void send() {
    Phase was = Phase::Offered;
    if (!radio::canReport() || !phase.compare_exchange_strong(was, Phase::Sending)) return;
    bool ok = sendRecord();
    phase.store(ok ? Phase::Taken : Phase::Offered);
    Serial.printf("[report] %s\n", ok ? "sent" : "not sent");
    if (!ok) delay(3000);
}

}  // namespace report
}  // namespace dock
