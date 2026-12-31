#pragma once

#include <Arduino.h>
#include <SD.h>
#include <SPI.h>

namespace dock {
namespace card {

constexpr int CS = 1, ENABLE = 2, DETECT = 43, CLK = 7, MISO_PIN = 8, MOSI_PIN = 9;

inline void drive(int pin, int level) {
    digitalWrite(pin, level);
    pinMode(pin, OUTPUT);
}

inline void off() {
    SD.end();
    SPI.end();
    drive(CS, LOW);
    drive(CLK, LOW);
    drive(MOSI_PIN, LOW);
    pinMode(MISO_PIN, INPUT);
    drive(ENABLE, HIGH);  // AO3401A, on at reset through R8/R9
}

inline bool present() {
    if (digitalRead(DETECT) != LOW) return false;
    delay(50);
    return digitalRead(DETECT) == LOW;
}

// Writer task, holding the reader lock. Times need checking on the real rail.
inline bool mount() {
    off();
    delay(500);  // about five nominal R10 / C9 time constants
    if (!present()) return false;
    digitalWrite(ENABLE, LOW);
    delay(20);
    digitalWrite(CS, HIGH);
    SPI.begin(CLK, MISO_PIN, MOSI_PIN, CS);
    if (SD.begin(CS, SPI, 4000000, "/sd", 5, false)) return true;
    off();
    return false;
}

}  // namespace card
}  // namespace dock
