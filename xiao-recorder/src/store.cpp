#include "store.h"

#include <SD.h>
#include <SPI.h>
#include <errno.h>
#include <esp_task_wdt.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifdef AS11_DOCK
#include "dock/card.h"
#include <atomic>
#endif

namespace store {
namespace {

#ifndef AS11_DOCK
// The Sense board's card slot.
constexpr int PIN_CS = 21, PIN_SCK = 7, PIN_MISO = 8, PIN_MOSI = 9;
#endif
constexpr uint32_t SYNC_MS = 10000;      // the most a power cut can lose
constexpr uint32_t FILE_MS = 3600000;
constexpr uint32_t RETRY_MS = 5000;
constexpr int QUEUE_DEPTH = 20000;       // over five hours in PSRAM if the card fails

struct Record {
    uint32_t size;       // of data
    uint8_t data[];
};

#ifdef AS11_DOCK
std::atomic<uint32_t> writerBeat{0};
#endif
QueueHandle_t queue;
SemaphoreHandle_t readers;
volatile bool cardOk = false;
volatile uint32_t files = 0, records = 0, dropped = 0, errors = 0, pending = 0;
volatile uint64_t freeBytes = 0;

// Writer task only.
int fd = -1;
uint32_t openedAt, syncedAt;
char bootId[9];                          // set once, before the task starts
std::vector<Record*> unsynced;           // written, but not yet known to be on the card

void push(const char* tag, const void* body, size_t len) {
    size_t tagLen = tag ? 4 : 0;
    uint32_t bodyLen = tagLen + len;
    auto* r = (Record*)ps_malloc(sizeof(Record) + 8 + bodyLen);
    if (!r) {
        dropped = dropped + 1;
        return;
    }
    r->size = 8 + bodyLen;
    if (tag) memcpy(r->data + 8, tag, 4);
    memcpy(r->data + 8 + tagLen, body, len);
    uint32_t crc = as11::crc32(r->data + 8, bodyLen);
    memcpy(r->data, &bodyLen, 4);
    memcpy(r->data + 4, &crc, 4);
    if (xQueueSend(queue, &r, 0) != pdTRUE) {
        free(r);
        dropped = dropped + 1;
    }
}

bool mount() {
    while (xSemaphoreTake(readers, pdMS_TO_TICKS(1000)) != pdTRUE) esp_task_wdt_reset();
#ifdef AS11_DOCK
    bool ok = dock::card::mount();
#else
    SD.end();
    bool ok = SD.begin(PIN_CS, SPI, 20000000, "/sd", 5, false);
#endif
    xSemaphoreGive(readers);
    if (!ok) return false;
    if (mkdir(DIR, 0777) && errno != EEXIST) return false;
    freeBytes = SD.totalBytes() - SD.usedBytes();
    return true;
}

void closeFile() {
    if (fd >= 0) close(fd);
    fd = -1;
}

bool sync() {
    if (unsynced.empty()) return true;
    if (fd < 0 || fsync(fd)) return false;
    for (Record* r : unsynced) free(r);
    records = records + unsynced.size();
    unsynced.clear();
    syncedAt = millis();
    return true;
}

bool openFile() {
    char path[48];
    snprintf(path, sizeof path, "%s/%s-%04u.log", DIR, bootId, (unsigned)files);
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
    files = files + 1;
    openedAt = syncedAt = millis();
    return fd >= 0;
}

bool put(Record* r) { return write(fd, r->data, r->size) == (ssize_t)r->size; }

// After an error everything unsynced goes to a new file; the reader drops
// duplicates.
bool recover() {
    closeFile();
    if (!mount() || !openFile()) return false;
    for (Record* r : unsynced)
        if (!put(r)) return false;
    return sync();
}

void untilOk(bool ok) {
    while (!ok) {
        cardOk = false;
        errors = errors + 1;
        esp_task_wdt_reset();
#ifdef AS11_DOCK
        writerBeat.store(millis());
#endif
        Serial.printf("[store] card error (errno %d), retrying\n", errno);
        ok = recover();
        if (!ok) vTaskDelay(pdMS_TO_TICKS(RETRY_MS));
    }
    cardOk = true;
}

void writer(void*) {
    esp_task_wdt_add(nullptr);
    unsynced.reserve(64);
    cardOk = mount();
    Serial.printf("[store] card %s\n", cardOk ? "ready" : "not usable");
    uint32_t mountTried = millis();
    for (;;) {
        esp_task_wdt_reset();
#ifdef AS11_DOCK
        writerBeat.store(millis());
#endif
#ifdef AS11_DOCK
        if (cardOk && digitalRead(dock::card::DETECT) == HIGH) {
            delay(50);
            if (digitalRead(dock::card::DETECT) == HIGH) {
                cardOk = false;
                closeFile();
                xSemaphoreTake(readers, portMAX_DELAY);
                dock::card::off();
                xSemaphoreGive(readers);
                if (!unsynced.empty()) untilOk(false);
            }
        }
#endif
        Record* r = nullptr;
        bool got = xQueueReceive(queue, &r, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (got && r) {
            unsynced.push_back(r);
            pending = unsynced.size();
            if (fd >= 0 && millis() - openedAt > FILE_MS) {
                // Finish the hour without the new record, then start a file.
                unsynced.pop_back();
                untilOk(sync());
                unsynced.push_back(r);
                closeFile();
            }
            untilOk((fd >= 0 || openFile()) && put(r));
        }
        bool end = got && !r;
        // With nothing written there is nothing to learn about the card.
        if (!unsynced.empty() && (end || millis() - syncedAt > SYNC_MS || unsynced.size() >= 60)) untilOk(sync());
        if (end) {
            closeFile();
            if (cardOk) freeBytes = SD.totalBytes() - SD.usedBytes();
        }
        pending = unsynced.size();
        if (!cardOk && millis() - mountTried > RETRY_MS) {
            cardOk = mount();
            mountTried = millis();
        }
    }
}

}  // namespace

bool begin() {
    snprintf(bootId, sizeof bootId, "%08x", (unsigned)esp_random());
    readers = xSemaphoreCreateMutex();
#ifdef AS11_DOCK
    writerBeat.store(millis());
    pinMode(dock::card::DETECT, INPUT_PULLUP);
    dock::card::off();
#else
    SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_CS);
#endif
    static StaticQueue_t control;
    auto* slots = (uint8_t*)ps_malloc(QUEUE_DEPTH * sizeof(Record*));
    if (!readers || !slots) return false;
    queue = xQueueCreateStatic(QUEUE_DEPTH, sizeof(Record*), slots, &control);
    return queue && xTaskCreatePinnedToCore(writer, "store", 6144, nullptr, 3, nullptr, 1) == pdPASS;
}

#ifdef AS11_DOCK
bool writerHealthy() {
    uint32_t beat = writerBeat.load();
    // Include card discharge, mount and the 5 second retry delay.
    return millis() - beat < 10000;
}

// Also called for a start that failed before there was a queue.
void note(const std::string& json) {
    if (queue) push("STAT", json.data(), json.size());
}
#endif

Reader::Reader() { xSemaphoreTake(readers, portMAX_DELAY); }
Reader::~Reader() { xSemaphoreGive(readers); }
bool Reader::ok() const { return cardOk; }

void block(const as11::Bytes& cds1) { push(nullptr, cds1.data(), cds1.size()); }

void event(const std::string& json) { push("EVNT", json.data(), json.size()); }

void time(uint64_t machineMs, uint64_t utcMs) {
    uint64_t body[2] = {machineMs, utcMs};
    push("TIME", body, sizeof body);
}

void endSession() {
    Record* none = nullptr;
#ifdef AS11_DOCK
    if (xQueueSend(queue, &none, 0) != pdTRUE) dropped = dropped + 1;
#else
    xQueueSend(queue, &none, pdMS_TO_TICKS(1000));
#endif
}

const char* bootName() { return bootId; }

Status status() {
    return {cardOk, files, records, (uint32_t)uxQueueMessagesWaiting(queue) + pending, dropped, errors, freeBytes};
}

}  // namespace store
