#include "link.h"

#include <ArduinoJson.h>
#include <NimBLEDevice.h>
#include <Preferences.h>
#include <esp_task_wdt.h>
#include <freertos/stream_buffer.h>
#include <mbedtls/aes.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>

#include "frame.h"
#include "ntp.h"
#include "secrets_file.h"
#include "store.h"
#include "stream.h"

namespace machine {
namespace {

using as11::Bytes;

const NimBLEUUID SERVICE("0000fd56-0000-1000-8000-00805f9b34fb");
const NimBLEUUID WRITE("a6220002-35f1-4b20-afae-cb089d2044aa");
const NimBLEUUID NOTIFY("a6220003-35f1-4b20-afae-cb089d2044aa");

constexpr uint32_t SCAN_MS = 15000;
constexpr uint32_t RETRY_MS = 5000;
constexpr uint32_t PAIRING_LOST_RETRY_MS = 600000;
constexpr uint32_t CALL_MS = 10000;
constexpr uint32_t STALL_MS = 30000;
constexpr uint32_t QUIET_MS = 900000;     // therapy off before it is lent: longer than a break at night
constexpr uint32_t LEND_WAIT_MS = 20000;
constexpr uint32_t POLL_MS = 30000;       // in case the therapy event is missed
constexpr uint32_t TIME_EVERY_MS = 60000;
constexpr size_t RX_SIZE = 256 * 1024;
constexpr int VERIFICATION_FAILURE = -11005;

// "_TGT" exists only on machines with ASV; the others may refuse it.
const char* const STREAM_IDS =
    "[\"_RFL\",\"_MKP\",\"_MKF\",\"_MKI\",\"_MKE\",\"_LKF\",\"_RR2\",\"_TD2\",\"_MV2\",\"_SNI\",\"_FFL\",\"_HRT\",\"_SAO\"%s]";

StreamBufferHandle_t rx;
NimBLEClient* client;
NimBLERemoteCharacteristic* writer;
NimBLEAdvertisedDevice found;
volatile bool haveFound = false;

SemaphoreHandle_t lock;
Status st = {};
volatile bool wantPause = false;
volatile uint32_t restFrom = 0, restMs = 0;
volatile uint32_t lendMs = 0;             // asked for by lend(), 0 when done
volatile bool lent = false;
uint32_t lastBlockAt = 0;

// Everything below belongs to the link task.
as11::Reassembler frames;
uint8_t master[32], sessionKey[32];
bool encrypted = false;
bool therapy = false, streaming = false, lending = false;
int nextId;
int waitingFor = 0;
JsonDocument reply;
std::string fgState;                      // what the machine last said, "" if not known,
uint32_t fgFrom = 0;                      // and since when
uint32_t timeLoggedAt = 0;
uint32_t reportAt = 0;                    // when the previous stream report arrived
struct Tick {
    uint64_t machineMs;
    uint32_t atMs;
};
std::vector<Tick> beforeSync;             // clock samples from before NTP answered

void note(const char* fmt, ...) {
    char text[sizeof st.note];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    xSemaphoreTake(lock, portMAX_DELAY);
    bool changed = strcmp(text, st.note);
    strcpy(st.note, text);
    xSemaphoreGive(lock);
    if (changed && *text) Serial.printf("[link] %s\n", text);
}

template <typename F> void update(F f) {
    xSemaphoreTake(lock, portMAX_DELAY);
    f(st);
    xSemaphoreGive(lock);
}

// The machine's FGState, "" when it is not known.
void setState(const char* state) {
    therapy = !strcmp(state, "Therapy");
    if (fgState != state) fgFrom = millis();
    fgState = state;
    update([](Status& s) { s.therapy = therapy; });
}

// Only "Therapy" is known by name, so any change of state starts the wait again.
bool isQuiet() { return !fgState.empty() && !therapy && millis() - fgFrom > QUIET_MS; }

// ── crypto ──
Bytes unhex(const char* s) {
    Bytes out;
    size_t len = s ? strlen(s) : 1;
    if (len % 2) return {};
    for (size_t i = 0; i < len; i += 2) {
        if (!isxdigit(s[i]) || !isxdigit(s[i + 1])) return {};
        char pair[3] = {s[i], s[i + 1], 0};
        out.push_back(strtoul(pair, nullptr, 16));
    }
    return out;
}

Bytes encrypt(const std::string& text) {
    Bytes plain(2 + text.size());
    plain[0] = text.size();
    plain[1] = text.size() >> 8;
    memcpy(&plain[2], text.data(), text.size());
    plain.resize((plain.size() + 15) / 16 * 16);
    Bytes out(16 + plain.size());
    esp_fill_random(out.data(), 16);
    uint8_t iv[16];
    memcpy(iv, out.data(), 16);
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    mbedtls_aes_setkey_enc(&aes, sessionKey, 256);
    mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, plain.size(), iv, plain.data(), &out[16]);
    mbedtls_aes_free(&aes);
    return out;
}

bool decrypt(Bytes& payload) {
    if (payload.size() < 32 || payload.size() % 16) return false;
    Bytes plain(payload.size() - 16);
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    mbedtls_aes_setkey_dec(&aes, sessionKey, 256);
    mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, plain.size(), payload.data(), &payload[16], plain.data());
    mbedtls_aes_free(&aes);
    size_t len = plain[0] | plain[1] << 8;
    if (len + 2 > plain.size()) return false;
    payload.assign(plain.begin() + 2, plain.begin() + 2 + len);
    return true;
}

// ── what the machine sends ──
void logTime(const Tick& t) {
    if (ntp::synced()) store::time(t.machineMs, ntp::utcMs() - (millis() - t.atMs));
    else if (beforeSync.size() < 1000) beforeSync.push_back(t);
}

void logEarlierTimes() {
    if (beforeSync.empty() || !ntp::synced()) return;
    for (const Tick& t : beforeSync) logTime(t);
    beforeSync.clear();
}

as11::SecondAssembler assembler([](const Bytes& block, uint64_t endMs, bool full) {
    store::block(block);
    lastBlockAt = full ? millis() : reportAt;
    update([&](Status& s) {
        s.blocks++;
        s.lastBlockEndMs = endMs;
    });
    if (!timeLoggedAt || millis() - timeLoggedAt >= TIME_EVERY_MS) {
        logTime({endMs, lastBlockAt});
        timeLoggedAt = millis() | 1;
    }
});

void onEvents(JsonObjectConst params) {
    const char* id = params["dataId"] | "";
    if (!strcmp(id, "FGState") && !params["events"].is<JsonArrayConst>()) fgState.clear();
    for (JsonObjectConst e : params["events"].as<JsonArrayConst>()) {
        if (!strcmp(id, "FGState")) {
            if (e["value"].is<const char*>()) setState(e["value"]);
            else fgState.clear();
        } else if (!strcmp(id, "TherapyEvents-RespiratoryEvents")) {
            if (!(e["event"] | "")[0] || !(e["reportTime"] | "")[0]) continue;
            JsonDocument out;
            out["event"] = e["event"];
            out["reportTime"] = e["reportTime"];
            out["durationSeconds"] = (int)(e["durationSeconds"] | -1.0);
            out["backdateSeconds"] = (int)(e["backdateSeconds"] | -1.0);
            out["historical"] = false;
            std::string line;
            serializeJson(out, line);
            store::event(line);
            update([](Status& s) { s.events++; });
        }
    }
}

void onMessage(const Bytes& text) {
    JsonDocument doc;
    if (deserializeJson(doc, text.data(), text.size())) {
        update([](Status& s) { s.badFrames++; });
        return;
    }
    const char* method = doc["method"];
    if (method) {
        if (!strcmp(method, "StreamData")) {
            if (!streaming) return;
            assembler.onStreamData(doc["params"]);
            reportAt = millis();
        } else if (!strcmp(method, "EventNotification")) {
            onEvents(doc["params"]);
        }
    } else if (waitingFor && doc["id"] == waitingFor) {
        // Here, so that an event behind this answer has the last word.
        JsonVariantConst state = doc["result"]["FGState"];
        if (state.is<const char*>()) setState(state);
        reply = std::move(doc);
        waitingFor = 0;
    }
}

// Handles what has arrived, waiting up to `ms` for the first of it.
void pump(uint32_t ms) {
    uint8_t chunk[512];
    esp_task_wdt_reset();
    logEarlierTimes();
    size_t n = xStreamBufferReceive(rx, chunk, sizeof chunk, pdMS_TO_TICKS(ms));
    if (!n) return;
    frames.feed(chunk, n);
    as11::Frame f;
    while (frames.next(f)) {
        if (f.type & as11::ENCRYPTED_BIT) {
            if (!encrypted) continue;
            if (!decrypt(f.payload)) {
                update([](Status& s) { s.badFrames++; });
                continue;
            }
        }
        onMessage(f.payload);
    }
}

// ── requests ──
bool send(const Bytes& frame) {
    size_t chunk = client->getMTU() - 3;
    for (size_t at = 0; at < frame.size(); at += chunk)
        if (!writer->writeValue(&frame[at], std::min(chunk, frame.size() - at), true)) return false;
    return true;
}

// Sends one request and waits for its result, which stays in `reply`.
// `params` is JSON text. Leaves the reason in the note when it fails.
bool call(int id, const char* method, const std::string& params, int* errorCode = nullptr) {
    std::string text = "{\"id\":" + std::to_string(id) + ",\"jsonrpc\":\"" + (encrypted ? "1.0" : "2.0") +
                       "\",\"method\":\"" + method + "\",\"params\":" + params + "}";
    Bytes frame = encrypted ? as11::buildFrame(as11::APP_ENCRYPTED, encrypt(text))
                            : as11::buildFrame(as11::APP_PLAIN, Bytes(text.begin(), text.end()));
    reply.clear();
    waitingFor = id;
    if (!send(frame)) {
        waitingFor = 0;
        note("%s could not be sent", method);
        return false;
    }
    uint32_t start = millis();
    while (waitingFor && client->isConnected() && millis() - start < CALL_MS) pump(100);
    if (waitingFor) {
        waitingFor = 0;
        note("no answer to %s", method);
        return false;
    }
    if (!reply["error"].isNull() || reply.as<JsonObjectConst>()["result"].isUnbound()) {
        int code = reply["error"]["code"] | -1;
        if (errorCode) *errorCode = code;
        note("%s refused (%d)", method, code);
        return false;
    }
    return true;
}

bool openSession(bool& pairingLost) {
    int code = 0;
    encrypted = false;
    nextId = 2;
    if (!call(1, "RequestSession", "{\"clientId\":\"" AS11_CLIENT_ID "\"}", &code)) {
        pairingLost = code == VERIFICATION_FAILURE;
        if (pairingLost) note("the machine no longer knows this pairing");
        return false;
    }
    JsonObjectConst session = reply["result"].as<JsonObjectConst>();
    Bytes challenge = unhex(session["challenge"].as<const char*>());
    Bytes nonce = unhex(session["nonce"].as<const char*>());
    if (challenge.empty() || nonce.empty() || nonce.size() > 64) {
        note("session reply malformed");
        return false;
    }
    uint8_t mac[32];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), master, 32, challenge.data(), challenge.size(), mac);
    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02X", mac[i]);
    if (!call(1, "CheckSessionIntegrity", std::string("{\"response\":\"") + hex + "\"}")) return false;
    if (!reply["result"]["confirmation"].as<bool>()) {
        note("session integrity refused");
        return false;
    }
    Bytes seed(master, master + 32);
    seed.insert(seed.end(), nonce.begin(), nonce.end());
    mbedtls_sha256_ret(seed.data(), seed.size(), sessionKey, 0);
    encrypted = true;
    return true;
}

bool readState() {
    if (!call(nextId++, "Get", "[\"SerialNumber\",\"FGState\"]")) return false;
    assembler.setSerial(reply["result"]["SerialNumber"] | "");
    if (!reply["result"]["FGState"].is<const char*>()) fgState.clear();
    return true;
}

bool startStream(const char* extra) {
    char ids[160];
    snprintf(ids, sizeof ids, STREAM_IDS, extra);
    return call(nextId++, "StartStream",
                std::string("{\"dataIds\":") + ids + ",\"sampleIntervalMs\":40,\"reportIntervalMs\":200}");
}

// ── the radio ──
class ScanCallbacks : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice* d) override {
        if (haveFound) return;
        const char* address = AS11_ADDRESS;
        bool match = *address ? !strcasecmp(d->getAddress().toString().c_str(), address)
                              : d->isAdvertisingService(SERVICE) || d->getName().rfind("ResMed ", 0) == 0;
        if (!match) return;
        found = *d;
        haveFound = true;
        NimBLEDevice::getScan()->stop();
    }
} scanCallbacks;

void onNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
    if (xStreamBufferSpacesAvailable(rx) < len) {
        update([&](Status& s) { s.rxDropped += len; });
        return;
    }
    xStreamBufferSend(rx, data, len, 0);
}

bool letGo() { return wantPause || millis() - restFrom < restMs; }

bool scan() {
    haveFound = false;
    NimBLEScan* s = NimBLEDevice::getScan();
    s->start(SCAN_MS);
    uint32_t start = millis();
    while (!haveFound && !letGo() && millis() - start < SCAN_MS) {
        esp_task_wdt_reset();
        delay(50);
    }
    s->stop();
    s->clearResults();
    if (!haveFound) note("machine not found (out of range, or connected to something else)");
    return haveFound;
}

bool connect() {
    frames.reset();
    xStreamBufferReset(rx);
    if (!client->connect(&found)) {
        note("could not connect (%d)", client->getLastError());
        return false;
    }
    update([](Status& s) { s.connected = true; });
    client->setDataLen(251);
    NimBLERemoteService* service = client->getService(SERVICE);
    writer = service ? service->getCharacteristic(WRITE) : nullptr;
    NimBLERemoteCharacteristic* notify = service ? service->getCharacteristic(NOTIFY) : nullptr;
    if (!writer || !notify || !notify->subscribe(true, onNotify)) {
        note("the machine's service is not usable");
        return false;
    }
    Serial.printf("[link] connected, MTU %u\n", client->getMTU());
    return true;
}

void record() {
    streaming = true;
    timeLoggedAt = 0;
    lastBlockAt = 0;
    update([](Status& s) {
        s.streaming = true;
        s.sessions++;
    });
    uint32_t progress = millis();
    bool ok = startStream(",\"_TGT\"") || (client->isConnected() && startStream(""));
    if (ok) {
        note("");
        Serial.println("[link] recording");
    }
    while (ok && client->isConnected() && therapy && !wantPause) {
        pump(1000);
        if (lastBlockAt) progress = lastBlockAt;
        if (millis() - progress > STALL_MS) {
            note("the stream stalled");
            break;
        }
    }
    if (client->isConnected())
        call(nextId++, "StartStream", "{\"dataIds\":[],\"sampleIntervalMs\":40,\"reportIntervalMs\":200}");
    while (!xStreamBufferIsEmpty(rx)) pump(0);
    assembler.flush();
    if (lastBlockAt) logTime({st.lastBlockEndMs, lastBlockAt});
    streaming = false;
    store::endSession();
    update([](Status& s) { s.streaming = false; });
    Serial.println("[link] recording ended");
}

// One connection, from finding the machine to losing it.
// Returns how long to wait before the next.
uint32_t once() {
    bool pairingLost = false;
    if (!scan() || !connect()) return RETRY_MS;
    if (!openSession(pairingLost)) return pairingLost ? PAIRING_LOST_RETRY_MS : RETRY_MS;
    if (!readState()) return RETRY_MS;
    // One call: a second would replace the first one's subscriptions.
    if (!call(nextId++, "SubscribeEvent", "{\"dataIds\":[\"FGState\",\"TherapyEvents-RespiratoryEvents\"]}"))
        return RETRY_MS;
    note("");
    uint32_t polled = millis();
    while (client->isConnected() && !wantPause && (therapy || !letGo())) {
        if (therapy) {
            record();
            return 0;   // a fresh session for the next one
        }
        if (lendMs) {
            // Therapy may have started without a word of it reaching us yet.
            if (!readState()) return 0;
            while (!xStreamBufferIsEmpty(rx)) pump(0);
            if (therapy) continue;
            if (isQuiet()) {
                lending = true;
                return 0;
            }
            lendMs = 0;
        }
        pump(1000);
        update([](Status& s) { s.quiet = isQuiet(); });
        if (!therapy && millis() - polled > POLL_MS) {
            if (!readState()) return 0;
            polled = millis();
            int rssi = client->getRssi();
            update([&](Status& s) { s.rssi = rssi; });
        }
    }
    return 0;
}

void task(void*) {
    esp_task_wdt_add(nullptr);
    for (;;) {
        esp_task_wdt_reset();
        logEarlierTimes();
        if (letGo()) {
            note(wantPause ? "paused" : "waiting for the setup page");
            delay(500);
            continue;
        }
        uint32_t wait = once();
        if (client->isConnected()) client->disconnect();
        for (int i = 0; i < 50 && client->isConnected(); i++) delay(100);
        encrypted = false;
        setState("");
        update([](Status& s) { s.connected = s.quiet = false; });
        if (lending && !client->isConnected()) {
            note("let go of the machine to upload");
            lent = true;
            for (uint32_t start = millis(); millis() - start < lendMs; delay(100)) esp_task_wdt_reset();
            lendMs = 0;   // or the next connection would be lent as well
            lent = false;
        }
        lending = false;
        for (uint32_t start = millis(); millis() - start < wait && !letGo(); delay(100)) esp_task_wdt_reset();
    }
}

}  // namespace

void begin() {
    lock = xSemaphoreCreateMutex();
    static StaticStreamBuffer_t control;
    rx = xStreamBufferCreateStatic(RX_SIZE, 1, (uint8_t*)ps_malloc(RX_SIZE + 1), &control);

    Preferences prefs;
    prefs.begin("as11", true);
    wantPause = prefs.getBool("paused", false);
    prefs.end();

    Bytes key = unhex(AS11_MASTER_KEY);
    if (key.size() != 32 || !*AS11_CLIENT_ID) {
        note("no pairing in secrets.h");
        return;
    }
    memcpy(master, key.data(), 32);

    NimBLEDevice::init("");
    NimBLEDevice::setMTU(517);
    NimBLEDevice::setPower(9);
    NimBLEScan* s = NimBLEDevice::getScan();
    s->setScanCallbacks(&scanCallbacks);
    s->setActiveScan(true);
    s->setInterval(100);
    s->setWindow(60);
    client = NimBLEDevice::createClient();
    client->setConnectionParams(24, 40, 0, 400);
    client->setConnectTimeout(20000);
    xTaskCreatePinnedToCore(task, "link", 12288, nullptr, 5, nullptr, 1);
}

void pause(bool on) {
    Preferences prefs;
    prefs.begin("as11", false);
    prefs.putBool("paused", on);
    prefs.end();
    wantPause = on;
}

void rest(uint32_t ms) {
    restMs = 0;
    restFrom = millis();
    restMs = ms;
}

bool lend(uint32_t ms) {
    lendMs = ms;
    for (uint32_t start = millis(); !lent && lendMs && millis() - start < LEND_WAIT_MS;) delay(50);
    if (lent) return true;
    lendMs = 0;   // also ends one granted just now
    return false;
}

void takeBack() { lendMs = 0; }

Status status() {
    xSemaphoreTake(lock, portMAX_DELAY);
    Status s = st;
    xSemaphoreGive(lock);
    s.paused = wantPause;
    s.lastStreamAgoMs = lastBlockAt ? millis() - lastBlockAt : UINT32_MAX;
    return s;
}

}  // namespace machine
