#include <Arduino.h>
#include <esp_task_wdt.h>

#include "link.h"
#include "net.h"
#include "push.h"
#include "store.h"

void setup() {
    Serial.begin(115200);
    Serial.setTxTimeoutMs(0);          // never wait for a USB host
    esp_task_wdt_init(90, true);       // longer than any Bluetooth timeout
    esp_task_wdt_add(nullptr);
    store::begin();
    machine::begin();
    net::begin();
    push::begin();
}

void loop() {
    esp_task_wdt_reset();
    net::loop();
    delay(5);
}
