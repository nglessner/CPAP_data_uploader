#include "wifi_setup.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <WiFi.h>

#include <algorithm>
#include <vector>

#include "link.h"
#include "secrets_file.h"
#include "store.h"

#ifndef HOSTNAME
#define HOSTNAME "as11-xiao"
#endif
#ifndef SETUP_PASSWORD
#define SETUP_PASSWORD ""
#endif

namespace wifi {
namespace {

constexpr uint32_t SCAN_MS = 20000;
constexpr uint32_t JOIN_MS = 8000;          // then the next access point
constexpr uint32_t RETRY_MS = 500;
constexpr uint32_t AGAIN_MS = 30000;
// Our own network is hopelessly slow next to a Bluetooth connection, so the
// machine is let go while a phone needs it. The gaps let it back in even if a
// phone keeps joining by itself; once it records, our network is off.
constexpr uint32_t PAGE_MS = 120000;         // after each use of the page
constexpr uint32_t GREET_MS = 45000;         // after a phone joins
constexpr uint32_t GREET_AGAIN_MS = 120000;
constexpr uint32_t OPEN_AFTER_MS = 45000;    // a router restarting is not a trip
constexpr uint32_t REPLY_MS = 1500;          // let the page reach the phone first
constexpr size_t MAX_SAVED = 8;
constexpr bool CAN_SETUP = sizeof SETUP_PASSWORD > 8;    // WPA2's minimum

struct Known {
    String ssid, password;
};
struct Seen {
    String ssid;
    int rssi, channel;
    uint8_t bssid[6];
};
enum State { IDLE, SCANNING, JOINING, JOINED };

WebServer* web;
DNSServer dns;
std::vector<Known> saved;
std::vector<Seen> seen;         // every access point, strongest first
// The known ones still to try. All of them, not one per name: a strong access
// point may ignore us to steer us to 5 GHz while a weaker one lets us in.
std::vector<Seen> candidates;
State state = IDLE;
Seen target;                    // the one being joined
bool open = false, scanSoon = false, phoneHere = false, greet = false;
uint32_t since = 0, lostAt = 0, scanAt = 0, triedAt = 0, greetedAt = 0;
uint32_t busyAt = 0, busyMs = 0;    // a phone is using our network
volatile bool refused = false;

void load() {
    Preferences prefs;
    prefs.begin("wifi", true);
    String text = prefs.getString("saved", "[]");
    prefs.end();
    JsonDocument d;
    deserializeJson(d, text);
    for (JsonObject o : d.as<JsonArray>()) saved.push_back({o["s"].as<String>(), o["p"].as<String>()});
}

bool save() {
    JsonDocument d;
    JsonArray a = d.to<JsonArray>();
    for (auto& k : saved) {
        JsonObject o = a.add<JsonObject>();
        o["s"] = k.ssid;
        o["p"] = k.password;
    }
    String text;
    serializeJson(d, text);
    Preferences prefs;
    prefs.begin("wifi", false);
    bool ok = prefs.putString("saved", text) == text.length();
    prefs.end();
    return ok;
}

// A saved network wins over the one in secrets.h with the same name.
const char* passwordFor(const String& ssid) {
    for (auto& k : saved)
        if (k.ssid == ssid) return k.password.c_str();
    return *WIFI_SSID && ssid == WIFI_SSID ? WIFI_PASSWORD : nullptr;
}

void enter(State s) {
    state = s;
    since = millis();
}

void scan() {
    enter(SCANNING);
    WiFi.disconnect();
    WiFi.scanDelete();
    WiFi.scanNetworks(true);
}

void join() {
    const char* password = passwordFor(target.ssid);
    refused = false;
    triedAt = millis();
    if (password) WiFi.begin(target.ssid.c_str(), *password ? password : nullptr, target.channel, target.bssid);
}

void joinNext() {
    if (candidates.empty()) return enter(IDLE);
    target = candidates.front();
    candidates.erase(candidates.begin());
    enter(JOINING);
    join();
}

void scanned(int n) {
    seen.clear();
    for (int i = 0; i < n; i++) {
        Seen s{WiFi.SSID(i), WiFi.RSSI(i), WiFi.channel(i), {}};
        if (s.ssid.isEmpty()) continue;
        memcpy(s.bssid, WiFi.BSSID(i), 6);
        seen.push_back(s);
    }
    WiFi.scanDelete();
    std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.rssi > b.rssi; });
    candidates.clear();
    for (auto& s : seen)
        if (passwordFor(s.ssid)) candidates.push_back(s);
    Serial.printf("[wifi] %u access points in range, %u known\n", seen.size(), candidates.size());
    joinNext();
}

void busy(uint32_t ms) {
    busyAt = millis();
    busyMs = ms;
    machine::rest(ms);
}

void openSetup() {
    WiFi.mode(WIFI_AP_STA);
    if (!WiFi.softAP(HOSTNAME, SETUP_PASSWORD)) return;
    dns.start(53, "*", WiFi.softAPIP());
    open = true;
    Serial.println("[wifi] no known network; setup network open");
}

void closeSetup() {
    dns.stop();
    WiFi.softAPdisconnect(true);
    open = phoneHere = greet = false;
    busy(0);
}

bool throughSetup() { return open && web->client().localIP() == WiFi.softAPIP(); }

// Joining our own network already took the password.
bool allowed() {
    String origin = web->header("Origin");    // sent with every form: only ours may change things
    if (origin.length() && origin != "http://" + web->hostHeader()) {
        web->send(403, "text/plain", "wrong origin\n");
        return false;
    }
    if (throughSetup()) {
        greet = false;    // it would cut this short
        busy(PAGE_MS);
        return true;
    }
    if (CAN_SETUP && web->authenticate("admin", SETUP_PASSWORD)) return true;
    web->requestAuthentication();
    return false;
}

String escaped(const String& s) {
    String out;
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}

void sendPage(const String& body, int code = 200) {
    web->sendHeader("Cache-Control", "no-store");
    web->send(code, "text/html; charset=utf-8",
              "<!doctype html><meta name=viewport content='width=device-width'><title>AS11 recorder</title>"
              "<style>body{font:17px system-ui;max-width:26em;margin:1.5em auto;padding:0 1em}"
              "input,button{font:inherit;padding:.5em;box-sizing:border-box}input{width:100%;margin:.2em 0 .8em}"
              "li{margin:.6em 0}li form{display:inline}</style><h1>AS11 recorder</h1>" + body);
}

void handlePage() {
    if (!allowed()) return;
    machine::Status m = machine::status();
    store::Status c = store::status();
    String b = "<p>";
    b += m.paused ? "Paused" : throughSetup() ? "The AirSense is let go while you use this page. Leave this network before starting therapy" : m.connected ? "Connected to the AirSense" : "Not connected to the AirSense";
    b += c.cardOk ? ". Card has " + String((uint32_t)(c.freeBytes / 1000000)) + " MB free.</p>" : ". <b>Card is not working.</b></p>";
    b += "<p>" + (joined() ? "On Wi-Fi network <b>" + escaped(WiFi.SSID()) + "</b>" : String("Not on Wi-Fi")) + ".</p>";
    b += "<h2>Add a network</h2><form method=post action=/wifi><label>Name<input name=ssid list=seen maxlength=32 "
         "required autocapitalize=none autocomplete=off></label><datalist id=seen>";
    std::vector<String> names;
    for (auto& s : seen)
        if (std::find(names.begin(), names.end(), s.ssid) == names.end()) names.push_back(s.ssid);
    for (auto& name : names) b += "<option value=\"" + escaped(name) + "\">";
    b += "</datalist><label>Password<input name=password maxlength=63 autocapitalize=none autocomplete=off></label>"
         "<button>Save</button></form><p>2.4 GHz only. Networks with a sign-in page do not work.</p>";
    b += "<h2>Saved</h2><ul>";
    if (*WIFI_SSID) b += "<li>" + escaped(WIFI_SSID) + " (built in)";
    for (auto& k : saved)
        b += "<li>" + escaped(k.ssid) + " <form method=post action=/wifi><input type=hidden name=forget value=\"" +
             escaped(k.ssid) + "\"><button>Remove</button></form>";
    sendPage(b + "</ul>");
}

void handleChange() {
    if (!allowed()) return;
    bool forget = web->hasArg("forget");
    String ssid = web->arg(forget ? "forget" : "ssid"), password = web->arg("password");
    if (!forget && (ssid.isEmpty() || ssid.length() > 32 || password.length() > 63 ||
                    (password.length() && password.length() < 8)))
        return sendPage("<p>A Wi-Fi password has 8 to 63 characters. <a href=/>Back</a>", 400);
    std::vector<Known> before = saved;
    saved.erase(std::remove_if(saved.begin(), saved.end(), [&](const Known& k) { return k.ssid == ssid; }), saved.end());
    if (!forget) saved.insert(saved.begin(), {ssid, password});
    if (saved.size() > MAX_SAVED) {
        saved = before;
        return sendPage("<p>Eight networks are saved already. Remove one first. <a href=/>Back</a>", 400);
    }
    if (!save()) {
        saved = before;
        return sendPage("<p>Could not save that. <a href=/>Back</a>", 500);
    }
    if (joined() ? !passwordFor(WiFi.SSID()) : !forget) {
        scanSoon = true;
        scanAt = millis();
    }
    if (forget) return sendPage("<p>Removed. <a href=/>Back</a>");
    if (joined()) return sendPage("<p>Saved. It is used when this network is out of range. <a href=/>Back</a>");
    sendPage("<p>Saved. This setup network closes once the recorder has joined <b>" + escaped(ssid) +
             "</b>. If it is still here in a few minutes, that network is out of range or the password is wrong. <a href=/>Back</a>");
}

}  // namespace

bool joined() { return state == JOINED; }
bool serving() { return joined() || open; }

void begin(WebServer& server) {
    web = &server;
    load();
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);    // it would compete with loop()
    WiFi.setHostname(HOSTNAME);
    WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
        int reason = info.wifi_sta_disconnected.reason;
        Serial.printf("[wifi] link lost or refused, reason %d\n", reason);
        if (reason != WIFI_REASON_ASSOC_LEAVE) refused = true;    // that one is our own doing
    }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    server.on("/", HTTP_GET, handlePage);
    server.on("/wifi", HTTP_POST, handleChange);
    server.onNotFound([] {    // phones look for a sign-in page this way
        if (!throughSetup()) return web->send(404, "text/plain", "not found\n");
        web->sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/");
        web->send(302, "text/plain", "");
    });
}

void start() {
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(true);    // required while Bluetooth is running
    lostAt = millis();
    scan();
}

void stop() {
    if (open) closeSetup();
    WiFi.scanDelete();
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    scanSoon = false;
    enter(IDLE);
}

void loop() {
    uint32_t now = millis();
    if (open) {
        dns.processNextRequest();
        bool phone = WiFi.softAPgetStationNum();
        if (phone && !phoneHere) greet = true;
        if (!phone && phoneHere) {
            greet = false;
            busy(0);
        }
        if (greet && (!greetedAt || now - greetedAt > GREET_AGAIN_MS)) {
            greet = false;
            greetedAt = now;
            busy(GREET_MS);
        }
        phoneHere = phone;
    }
    if (scanSoon && now - scanAt > REPLY_MS) {
        scanSoon = false;
        lostAt = now;
        return scan();
    }
    switch (state) {
        case SCANNING: {
            int n = WiFi.scanComplete();
            if (n >= 0) scanned(n);
            // The library calls a scan failed after 6 s, but with our own network
            // open it takes longer and still delivers.
            else if (now - since > SCAN_MS) enter(IDLE);
            break;
        }
        case JOINING:
            if (WiFi.status() == WL_CONNECTED) {
                if (open) closeSetup();
                enter(JOINED);
            } else if (now - since > JOIN_MS) {
                Serial.printf("[wifi] could not join (%d)\n", WiFi.status());
                WiFi.disconnect();
                joinNext();
            } else if (refused && now - triedAt > RETRY_MS) {
                join();    // some access points ignore the first tries
            }
            break;
        case JOINED:
            if (WiFi.status() != WL_CONNECTED) {
                lostAt = now;
                scan();
            }
            break;
        case IDLE:
            if (CAN_SETUP && !open && now - lostAt > OPEN_AFTER_MS) openSetup();
            // Looking around would interrupt a phone that is using the page. One that
            // merely stays connected must not keep us from finding its hotspot.
            if (now - since > AGAIN_MS && millis() - busyAt >= busyMs) scan();
            break;
    }
}

}  // namespace wifi
