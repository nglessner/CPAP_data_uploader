#include "push.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <dirent.h>
#include <esp_http_client.h>
#include <sys/stat.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "as11_push.h"
#include "link.h"
#include "ntp.h"
#include "secrets_file.h"
#include "store.h"
#include "wifi_setup.h"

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

constexpr uint32_t EVERY_MS = 600000;
constexpr int TIMEOUT_MS = 10000;
constexpr size_t CHUNK = 32768;

volatile uint32_t sent = 0, okAt = 0;
volatile int http = 0;
const char* volatile note = "not tried yet";

uint8_t* chunk;                          // in PSRAM
std::map<std::string, uint32_t> done;    // files the server has, and their size
char reply[128];
size_t replyLen;

bool clear() {
    machine::Status m = machine::status();
    return wifi::joined() && ntp::synced() && !m.therapy && !m.streaming;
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
    if (!clear()) return {0, 0};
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

// The card is only held while reading from it, never while the network is slow.
size_t readChunk(const std::string& path, uint32_t from) {
    store::Reader reader;
    if (!reader.ok()) return 0;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return 0;
    size_t n = fseek(f, from, SEEK_SET) ? 0 : fread(chunk, 1, CHUNK, f);
    fclose(f);
    return n;
}

// Files of earlier boots never change, so a sent one is not looked at again.
bool waiting(std::vector<std::pair<std::string, uint32_t>>& files) {
    store::Reader reader;
    DIR* dir = reader.ok() ? opendir(store::DIR) : nullptr;
    if (!dir) return false;
    while (dirent* e = readdir(dir)) {
        std::string name = e->d_name;
        if (name.size() != 17 || name.compare(13, 4, ".log")) continue;
        auto was = done.find(name);
        if (was != done.end() && name.compare(0, 8, store::bootName())) continue;
        struct stat info;
        if (stat((std::string(store::DIR) + "/" + name).c_str(), &info)) continue;
        if (was == done.end() || was->second != info.st_size) files.push_back({name, info.st_size});
    }
    closedir(dir);
    std::sort(files.begin(), files.end());
    return true;
}

const char* round() {
    std::vector<std::pair<std::string, uint32_t>> files;
    if (!waiting(files)) return "card not ready";
    if (files.empty()) return nullptr;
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
    for (auto& file : files) {
        const std::string& name = file.first;
        std::string path = std::string(store::DIR) + "/" + name;
        if (!as11::pushFile(
                file.second, [&](uint32_t from) { return readChunk(path, from); },
                [&](uint32_t offset, size_t n) { return post(client, name, offset, n); })) {
            problem = clear() ? "server did not take a file" : "stopped for therapy or Wi-Fi";
            break;
        }
        done[name] = file.second;
    }
    esp_http_client_cleanup(client);
    return problem;
}

void task(void*) {
    bool wasClear = false;
    uint32_t triedAt = 0;
    for (;;) {
        delay(5000);
        bool now = clear();
        if (now && (!wasClear || millis() - triedAt > EVERY_MS)) {
            const char* problem = round();
            note = problem ? problem : "all sent";
            if (!problem) okAt = millis();
            Serial.printf("[push] %s (HTTP %d)\n", note, http);
            triedAt = millis();
        }
        wasClear = now;
    }
}

}  // namespace

void begin() {
    if (!*SLEEP_URL || !*SLEEP_TOKEN) {
        note = "off";
        return;
    }
    chunk = (uint8_t*)ps_malloc(CHUNK);
    // The lowest priority there is above idle: Bluetooth and the card come first.
    if (chunk) xTaskCreatePinnedToCore(task, "push", 12288, nullptr, 1, nullptr, 1);
}

Status status() { return {note, http, sent, okAt}; }

}  // namespace push
