#include "net.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <WiFi.h>
#include <dirent.h>
#include <esp_sntp.h>
#include <esp_task_wdt.h>
#include <sys/stat.h>
#include <sys/time.h>

#include "link.h"
#include "ntp.h"
#include "secrets_file.h"
#include "store.h"

#ifndef HOSTNAME
#define HOSTNAME "as11-xiao"
#endif

namespace {
volatile bool timeSynced = false;
}

namespace ntp {

void begin() {
    sntp_set_time_sync_notification_cb([](timeval*) { timeSynced = true; });
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
}
bool synced() { return timeSynced; }
uint64_t utcMs() {
    timeval tv;
    gettimeofday(&tv, nullptr);
    return tv.tv_sec * 1000ULL + tv.tv_usec / 1000;
}

}  // namespace ntp

namespace net {
namespace {

constexpr uint32_t BOOT_MS = 60000;       // on at boot until NTP answers or this passes
constexpr uint32_t AFTER_MS = 60000;      // a short break in therapy keeps it off
constexpr uint32_t REJOIN_MS = 30000;

WebServer server(80);
bool on = false, up = false;
bool streamed = false;
uint32_t streamedAt = 0, triedAt = 0;

bool allowed() {
    if (*HTTP_TOKEN && server.header("Authorization") == "Bearer " HTTP_TOKEN) return true;
    server.send(401, "text/plain", "token required\n");
    return false;
}

void sendJson(const JsonDocument& doc) {
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
}

void handleStatus() {
    if (!allowed()) return;
    machine::Status m = machine::status();
    store::Status s = store::status();
    JsonDocument d;
    d["built"] = __DATE__ " " __TIME__;
    d["uptime_s"] = millis() / 1000;
    d["reset_reason"] = (int)esp_reset_reason();
    d["utc_ms"] = ntp::synced() ? ntp::utcMs() : 0;
    d["heap"] = ESP.getFreeHeap();
    d["heap_min"] = ESP.getMinFreeHeap();
    d["psram"] = ESP.getFreePsram();
    d["wifi_rssi"] = WiFi.RSSI();
    JsonObject mo = d["machine"].to<JsonObject>();
    mo["paused"] = m.paused;
    mo["connected"] = m.connected;
    mo["therapy"] = m.therapy;
    mo["streaming"] = m.streaming;
    mo["rssi"] = m.rssi;
    mo["sessions"] = m.sessions;
    mo["blocks"] = m.blocks;
    mo["events"] = m.events;
    mo["rx_dropped"] = m.rxDropped;
    mo["bad_frames"] = m.badFrames;
    mo["last_block_end_ms"] = m.lastBlockEndMs;
    mo["note"] = m.note;
    JsonObject so = d["card"].to<JsonObject>();
    so["ok"] = s.cardOk;
    so["files"] = s.files;
    so["records"] = s.records;
    so["queued"] = s.queued;
    so["dropped"] = s.dropped;
    so["errors"] = s.errors;
    so["free_bytes"] = s.freeBytes;
    sendJson(d);
}

void handleFiles() {
    if (!allowed()) return;
    store::Reader reader;
    if (!reader.ok()) return server.send(503, "text/plain", "card not ready\n");
    DIR* dir = opendir(store::DIR);
    if (!dir) return server.send(503, "text/plain", "card not readable\n");
    JsonDocument d;
    JsonObject files = d.to<JsonObject>();
    while (dirent* e = readdir(dir)) {
        struct stat info;
        String path = String(store::DIR) + "/" + e->d_name;
        if (!stat(path.c_str(), &info)) files[(const char*)e->d_name] = info.st_size;
        esp_task_wdt_reset();
    }
    closedir(dir);
    sendJson(d);
}

void handleFile() {
    if (!allowed()) return;
    String name = server.arg("name");
    if (name.isEmpty() || name.indexOf('/') >= 0) return server.send(400, "text/plain", "bad name\n");
    if (machine::status().therapy) return server.send(503, "text/plain", "therapy is running\n");
    store::Reader reader;
    if (!reader.ok()) return server.send(503, "text/plain", "card not ready\n");
    FILE* f = fopen((String(store::DIR) + "/" + name).c_str(), "rb");
    if (!f) return server.send(404, "text/plain", "no such file\n");
    fseek(f, 0, SEEK_END);
    long size = ftell(f), from = server.arg("from").toInt();
    if (from < 0 || from > size) from = size;
    fseek(f, from, SEEK_SET);
    server.setContentLength(size - from);
    server.send(200, "application/octet-stream", "");
    static uint8_t buf[8192];
    WiFiClient client = server.client();
    for (long left = size - from; left > 0;) {
        size_t n = fread(buf, 1, min(left, (long)sizeof buf), f);
        // A short reply is fine: the reader asks for the rest another time.
        if (!n || client.write(buf, n) != n || machine::status().therapy) break;
        left -= n;
        esp_task_wdt_reset();
    }
    fclose(f);
}

void handlePause(bool paused) {
    if (!allowed()) return;
    machine::pause(paused);
    server.send(200, "text/plain", paused ? "paused\n" : "resumed\n");
}

void connected() {
    Serial.printf("[net] up as %s\n", WiFi.localIP().toString().c_str());
    ArduinoOTA.begin();    // also starts mDNS
    MDNS.addService("http", "tcp", 80);
    server.begin();
}

}  // namespace

void begin() {
    WiFi.persistent(false);
    WiFi.setHostname(HOSTNAME);
    static const char* headers[] = {"Authorization"};
    server.collectHeaders(headers, 1);
    server.on("/status", HTTP_GET, handleStatus);
    server.on("/files", HTTP_GET, handleFiles);
    server.on("/file", HTTP_GET, handleFile);
    server.on("/pause", HTTP_POST, [] { handlePause(true); });
    server.on("/resume", HTTP_POST, [] { handlePause(false); });
    ArduinoOTA.setHostname(HOSTNAME);
    ArduinoOTA.setPassword(HTTP_TOKEN);
    ArduinoOTA.onProgress([](unsigned, unsigned) { esp_task_wdt_reset(); });
}

void loop() {
    uint32_t now = millis();
    if (machine::status().streaming) {
        streamed = true;
        streamedAt = now;
    }
    bool booting = now < BOOT_MS && !ntp::synced();
    bool want = booting || !streamed || now - streamedAt > AFTER_MS;
    if (want && !on) {
        WiFi.mode(WIFI_STA);
        WiFi.setSleep(true);   // required while Bluetooth is running
        WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
        ntp::begin();
        on = true;
        triedAt = millis();
    } else if (!want && on) {
        Serial.println("[net] off for the night");
        if (up) {
            server.stop();
            ArduinoOTA.end();
        }
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        on = up = false;
    }
    if (!on) return;
    bool joined = WiFi.status() == WL_CONNECTED;
    if (joined && !up) connected();
    if (!joined && up) {
        server.stop();
        ArduinoOTA.end();
        triedAt = millis();
    }
    up = joined;
    if (!joined && millis() - triedAt > REJOIN_MS) {
        WiFi.disconnect();
        WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
        triedAt = millis();
    }
    if (joined) {
        server.handleClient();
        ArduinoOTA.handle();
    }
}

}  // namespace net
