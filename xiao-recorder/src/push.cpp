#include "push.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <dirent.h>
#include <esp_http_client.h>
#include <lwip/netdb.h>
#include <sys/stat.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "as11_push.h"
#include "ntp.h"
#include "store.h"
#ifdef AS11_DOCK
#include "dock/radio.h"
#include "dock/report.h"
#include "dock_config.h"
#else
#include "link.h"
#include "secrets_file.h"
#include "wifi_setup.h"
#endif

#ifndef HOSTNAME
#define HOSTNAME "as11-xiao"
#endif
#ifndef SLEEP_URL
#define SLEEP_URL ""
#endif
#ifndef SLEEP_TOKEN
#define SLEEP_TOKEN ""
#endif

// ESP-IDF's public authorities. Arduino has a header of the same name without it.
extern "C" esp_err_t esp_crt_bundle_attach(void* conf);

namespace push {
namespace {

// While the machine is connected, Wi-Fi manages well under 1 KB/s; without it
// about 60. So the machine is let go to send, but never for long: a start of
// therapy in that time is recorded late.
constexpr uint32_t LEND_MS = 240000;       // a night is 6 to 7 MB, at about 50 KB/s
constexpr uint32_t SEND_MS = 220000;       // so the last request mostly ends within LEND_MS
constexpr uint32_t EVERY_MS = 600000;
constexpr uint32_t FAILED_MS = 3600000;    // letting go for nothing
constexpr int TIMEOUT_MS = 10000;
constexpr int TRIES = 3;                   // unanswered in one round: Wi-Fi can need a moment
constexpr uint32_t AGAIN_MS = 3000;        // once the machine is let go
constexpr size_t CHUNK = 32768;

volatile uint32_t sent = 0, okAt = 0;
volatile int http = 0;
volatile bool failing = false;
const char* volatile note = "not tried yet";
constexpr const char* NO_SERVER = "server not found on this network";
constexpr const char* IN_USE = "the machine could not be let go";
constexpr const char* MORE = "more to send";
constexpr const char* NO_CARD = "card not ready";
constexpr const char* STOPPED = "stopped for therapy or Wi-Fi";

uint8_t* chunk;                          // in PSRAM
std::map<std::string, uint32_t> done;    // files the server has, and their size
char reply[128];
size_t replyLen;
uint32_t lentAt = 0;                     // when the machine was asked for
bool outOfTime;

bool clear() {
#ifdef AS11_DOCK
    return dock::radio::canUpload();
#else
    machine::Status m = machine::status();
    return wifi::joined() && ntp::synced() && !m.therapy && !m.streaming;
#endif
}

// Asked before letting go of the machine: away from home there is no server.
bool serverFound() {
    std::string host = SLEEP_URL + strlen("https://");
    host.resize(std::min(host.find_first_of(":/"), host.size()));
    addrinfo* found = nullptr;
    bool ok = !getaddrinfo(host.c_str(), nullptr, nullptr, &found) && found;
    if (found) freeaddrinfo(found);
    return ok;
}

esp_err_t onEvent(esp_http_client_event_t* e) {
    if (e->event_id == HTTP_EVENT_ON_DATA) {
        size_t n = std::min((size_t)e->data_len, sizeof reply - replyLen);
        memcpy(reply + replyLen, e->data, n);
        replyLen += n;
    }
    return ESP_OK;
}

as11::Answer post(esp_http_client_handle_t client, const std::string& name, uint32_t offset, size_t n) {
    outOfTime = millis() - lentAt > SEND_MS;
    if (outOfTime || !clear()) return {0, 0};
    std::string url = SLEEP_URL "/api/recorder/" HOSTNAME "/files/" + name + "?offset=" + std::to_string(offset);
    esp_http_client_set_url(client, url.c_str());
    esp_http_client_set_post_field(client, n ? (const char*)chunk : nullptr, n);
    replyLen = 0;
    if (esp_http_client_perform(client) != ESP_OK) {
        esp_http_client_close(client);
        http = 0;
        return {0, 0};
    }
    int status = http = esp_http_client_get_status_code(client);
    JsonDocument d;
    if (deserializeJson(d, reply, replyLen) || !d["size"].is<uint32_t>()) return {status == 200 ? 0 : status, 0};
    if (status == 200) sent = sent + n;
    return {status, d["size"]};
}

// Each of these holds the card only briefly: others wait for it, one of them the
// loop that turns Wi-Fi off when a stream starts.
size_t readChunk(const std::string& path, uint32_t from) {
    store::Reader reader;
    if (!reader.ok()) return 0;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return 0;
    size_t n = fseek(f, from, SEEK_SET) ? 0 : fread(chunk, 1, CHUNK, f);
    fclose(f);
    return n;
}

bool sizeOf(const std::string& path, uint32_t& size) {
    store::Reader reader;
    struct stat info;
    if (!reader.ok() || stat(path.c_str(), &info)) return false;
    size = info.st_size;
    return true;
}

bool ours(const char* name) {    // <boot id>-<number>.log
    return strspn(name, "0123456789abcdef") == 8 && name[8] == '-' && strspn(name + 9, "0123456789") == 4 &&
           !strcmp(name + 13, ".log");
}

// Files of earlier boots never change, so a sent one is not looked at again.
bool list(std::vector<std::string>& names) {
    store::Reader reader;
    DIR* dir = reader.ok() ? opendir(store::DIR) : nullptr;
    if (!dir) return false;
    while (dirent* e = clear() ? readdir(dir) : nullptr)
        if (ours(e->d_name) && (!done.count(e->d_name) || !strncmp(e->d_name, store::bootName(), 8)))
            names.push_back(e->d_name);
    closedir(dir);
    return clear();
}

const char* round() {
    std::vector<std::string> names;
    if (!list(names)) return clear() ? NO_CARD : STOPPED;
    std::sort(names.begin(), names.end());
    esp_http_client_config_t config = {};
    config.url = SLEEP_URL;
    config.method = HTTP_METHOD_POST;
    config.timeout_ms = TIMEOUT_MS;
    config.disable_auto_redirect = true;    // it would carry the token along
    config.event_handler = onEvent;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return "out of memory";
    esp_http_client_set_header(client, "Authorization", "Bearer " SLEEP_TOKEN);
    const char* problem = nullptr;
    bool lent = false;
    int tries = TRIES;
    outOfTime = false;
    for (auto& name : names) {
        std::string path = std::string(store::DIR) + "/" + name;
        uint32_t size = 0;
        bool sized = clear() && sizeOf(path, size);
        auto was = done.find(name);
        if (sized && was != done.end() && was->second == size) continue;
        if (sized && !lent) {
            bool found = serverFound();
            lentAt = millis();
            if (!found) problem = NO_SERVER;
#ifndef AS11_DOCK
            else if (!machine::lend(LEND_MS)) problem = IN_USE;
#endif
            if (problem) break;
            lent = true;
        }
        auto send = [&] {
            return as11::pushFile(
                size, [&](uint32_t from) { return readChunk(path, from); },
                [&](uint32_t offset, size_t n) { return post(client, name, offset, n); });
        };
        bool ok = sized && send();
        // Starts the file over, which first asks what of it has arrived.
        while (sized && !ok && !http && !outOfTime && clear() && --tries) {
            delay(AGAIN_MS);
            ok = send();
        }
        if (!ok) {
            problem = outOfTime  ? MORE
                      : !clear() ? STOPPED
                                 : "a file could not be read or sent";
            break;
        }
        done[name] = size;
    }
    esp_http_client_cleanup(client);
#ifndef AS11_DOCK
    if (lent) machine::takeBack();
#endif
    return problem;
}

void task(void*) {
    uint32_t triedAt = 0, wait = 0;
    for (;;) {
#ifdef AS11_DOCK
        delay(1000);    // a fault report has only 30 s
        dock::report::send();
        bool ready = clear();
#else
        delay(5000);
        bool ready = clear() && machine::status().quiet;
#endif
        if (ready && millis() - triedAt >= wait) {
            const char* problem = round();
            note = problem ? problem : "all sent";
            if (!problem) okAt = millis();
            Serial.printf("[push] %s (HTTP %d)\n", note, http);
            triedAt = millis();
            bool failed = problem && problem != MORE && problem != NO_SERVER && problem != IN_USE;
            // An interrupted round says nothing about the network or the server.
            if (problem != STOPPED && problem != NO_CARD && problem != IN_USE) failing = problem && problem != MORE;
            wait = failed ? FAILED_MS : EVERY_MS;
        }
    }
}

}  // namespace

bool begin() {
    if (!*SLEEP_URL || !*SLEEP_TOKEN) {
        note = "off";
        return false;
    }
    if (strncmp(SLEEP_URL, "https://", 8)) {    // the token and recordings are private
        note = "SLEEP_URL must start with https://";
        return false;
    }
    chunk = (uint8_t*)ps_malloc(CHUNK);
    // The lowest priority there is above idle: Bluetooth and the card come first.
    return chunk && xTaskCreatePinnedToCore(task, "push", 12288, nullptr, 1, nullptr, 1) == pdPASS;
}

Status status() { return {note, http, sent, okAt, failing}; }

}  // namespace push
