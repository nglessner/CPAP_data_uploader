// A dock, its bus, card and Wi-Fi on virtual time. Tasks run one at a time
// and only switch where the real ones block, so data races do not show.
#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "esp.h"

void setup();
void loop();

namespace sim {

void run(double seconds);                 // of virtual time
bool until(std::function<bool()> done, double seconds);
void skip(double hours);                  // time that nobody uses, for a dock at rest
void at(double seconds, std::function<void()> what);  // from now
void spawn(const char* name, std::function<void()> body, int priority);
void boot();                              // setup(), then loop() for ever
double now();
[[noreturn]] void fail(const char* file, int line, const std::string& what);

// ---- what the board sees
extern uint32_t supplyMv;
extern double loopHang;                   // seconds the loop task stands still, once
extern bool button;
extern esp_reset_reason_t reset;
uint32_t& keptTries();                    // what RTC memory kept over the reset
bool standby();                           // U3 asleep: STB low
bool pinLatched();                        // IO6 held by GPIO, not by TWAI
extern double litAt;                      // when the light was last on, or -1

struct Frame { uint32_t id; std::vector<uint8_t> data; double at; };

// ---- the CAN controller, for injecting trouble
extern twai_status_info_t can;
extern std::vector<Frame> sent;           // by the dock
extern uint32_t acknowledged;             // frames of others, by the dock
extern uint32_t arbitrationsLost;         // by the dock
extern bool spoilLosses;                  // a bus error follows each lost arbitration
extern bool heldDominant;
extern uint32_t unread;                   // more frames that the driver claims to hold
void busError(int count = 1);
void raise(uint32_t alerts);

// ---- an invented AirSense
struct AirSense {
    bool on = false;
    bool deaf = false;                    // hears nothing, so acknowledges nothing
    std::string state = "Standby";
    std::string serial = "TEST0000001";
    std::function<std::string(const std::string& body)> answer;  // "" for silence, "-" for the default
    double cooling = 0;                   // seconds of heater use after therapy
    uint32_t streams = 0, asked = 0;
    void powerUp(double bootSeconds);     // starts by logging, needs an ACK
    void go(const std::string& state);
    void event(const std::string& name);  // scores a breathing event
    void burst(int frames);               // of a lower ID than the dock's
    void taken();                         // another recorder starts a stream
};
extern AirSense airsense;
extern std::vector<std::string> requests; // JSON bodies the AirSense got
constexpr uint64_t UTC = 1832979600000;   // at the start of the simulation
constexpr int64_t SLOW = 240000;          // the AirSense's clock runs ahead by this

// ---- card
struct Card {
    bool present = true, usable = true, failWrites = false;
    double hang = 0;                      // seconds the next fsync takes
    uint32_t mounts = 0;
    std::map<std::string, std::string> files, synced;
};
extern Card card;
int open(const char*, int flags, int mode = 0);
ssize_t write(int fd, const void*, size_t);
int fsync(int fd);
int close(int fd);
int mkdir(const char*, int mode);
std::vector<std::string> bodies(const char* tag, bool all = false);  // records on the card

// ---- Wi-Fi
struct Wifi {
    bool inited = false, started = false, up = false, internet = true;
    int mode = 0, power = 0;
    std::string ssid, password;           // of the last configuration
    std::map<std::string, std::string> around;  // networks that would accept us
    std::vector<std::string> joins;
    bool stuck = false;                   // esp_wifi_stop fails
};
extern Wifi wifi;
extern bool pushing;
extern bool uploadFails;                  // the last routine upload did
extern bool noServer;                     // none is configured

// ---- the Sleep server, for fault reports
struct Cloud {
    bool up = true;
    int refuses = 0;                      // answers this status to everything
    bool loseAnswer = false;              // keeps the next record but is not heard
    double takes = 0.3;                   // seconds for a request
    uint32_t requests = 0;
    std::map<std::string, std::string> files;
};
extern Cloud cloud;
std::vector<std::string> reports();       // the JSON of each record it has
extern std::map<std::string, std::string> nvs;

struct Answer { esp_err_t result; int status; std::string body; bool served; };
Answer http(const char* method, const char* path, const std::string& body = "",
            const char* host = "192.168.4.1", const char* origin = "http://192.168.4.1",
            const char* type = "application/json");

}  // namespace sim

#define CHECK(x) do { if (!(x)) sim::fail(__FILE__, __LINE__, #x); } while (0)
