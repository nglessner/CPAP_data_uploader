// What the assembled dock does, with its own sources and an invented bus,
// AirSense, card and Wi-Fi. Each case runs in a process of its own, because
// the firmware keeps its state for as long as it has power.
#include <ArduinoJson.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unity.h>
#include "dock_can.h"
#include "dock_setup.h"
#include "gate.h"
#include "radio.h"
#include "sim.h"
#include "store.h"

using namespace sim;
using std::string;

// SIM_CARD=<folder> keeps each case's card files, to try them on the server.
static void keepCard(const char* name) {
    const char* folder = getenv("SIM_CARD");
    if (!folder) return;
    for (auto& f : card.synced) {
        FILE* file = fopen((string(folder) + "/" + name + "." + f.first.substr(f.first.rfind('/') + 1)).c_str(), "wb");
        CHECK(file && fwrite(f.second.data(), 1, f.second.size(), file) == f.second.size() && !fclose(file));
    }
}

static int isolated(const char* name, void (*body)()) {
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) {
        body();
        keepCard(name);
        fflush(stdout);
        _exit(0);
    }
    int status = -1;
    waitpid(pid, &status, 0);
    return status;
}
#define CASE(name) \
    static void body_##name(); \
    static void name() { TEST_ASSERT_EQUAL(0, isolated(#name, body_##name)); } \
    static void body_##name()

static JsonDocument last(const char* why) {
    JsonDocument found, d;
    for (auto& s : bodies("STAT", true)) {
        CHECK(!deserializeJson(d, s));
        if (d["why"] == why) found = d;
    }
    return found;
}
static double night(double seconds) { return getenv("SIM_NIGHT_S") ? atof(getenv("SIM_NIGHT_S")) : seconds; }
static size_t seconds() { return bodies("CDS1", true).size(); }

// Both get power at once, as from the shared plug.
static void started() {
    airsense.powerUp(8);
    boot();
    CHECK(until([] { return airsense.asked >= 6; }, 40));
    run(1);
}
static void recording(double s = 60) {
    airsense.go("Therapy");
    run(s);
    CHECK(seconds() >= s - 3);
}
static void lockedOut(const char* gate) {
    CHECK(until([] { return standby(); }, 5));
    size_t frames = sent.size();
    run(600);
    CHECK(standby() && sent.size() == frames && !wifi.inited);
    JsonDocument d = last("lockout");
    if (d["gate"] != gate) fail(__FILE__, __LINE__, "gate reason is " + d["gate"].as<string>());
}

CASE(test_a_night_from_power_up_to_the_card) {
    wifi.around["built-in"] = "built-in-pass";
    started();
    CHECK(!standby() && !pinLatched() && acknowledged >= 41);
    double therapy = night(900);
    airsense.go("Therapy");
    run(therapy / 2);
    airsense.event("HypopneaEvent");
    run(therapy / 2);
    airsense.go("Standby");
    run(1200);  // long enough for Wi-Fi and a clock reading
    auto blocks = bodies("CDS1");
    CHECK(blocks.size() >= therapy - 2 && blocks.size() <= therapy + 2);
    for (auto& b : blocks) CHECK(b.substr(12, 1 + airsense.serial.size()) == char(airsense.serial.size()) + airsense.serial);
    CHECK(bodies("EVNT").size() == 1);
    CHECK(bodies("TIME").size() >= size_t(therapy / 61));
    CHECK(last("boot")["gate"] == "none" && last("lockout").isNull());
    JsonDocument end = last("session");
    CHECK(end["identified"] == true && end["timeouts"] == 0 && end["stalls"] == 0 && end["gaps"] == 0);
    for (auto& s : bodies("STAT")) CHECK(s.find(airsense.serial) == string::npos);
}

// Getting up at night: each start of therapy is recorded, however soon.
CASE(test_therapy_stopped_and_started_again_is_recorded_each_time) {
    wifi.around["built-in"] = "built-in-pass";
    started();
    double part = night(300);
    for (double pause : {0.3, 5.0, 600.0, 1.0}) {  // the long one is with Wi-Fi on
        airsense.go("Therapy");
        run(part);
        airsense.go("Standby");
        run(pause);
        CHECK(!standby());
    }
    run(1200);
    CHECK(seconds() >= 4 * part - 12 && last("lockout").isNull());
    int sessions = 0;
    for (auto& s : bodies("STAT")) sessions += s.find("\"why\":\"session\"") != string::npos;
    CHECK(sessions == 4);
}

CASE(test_waits_for_an_airsense_that_starts_late) {
    airsense.powerUp(45);
    boot();
    run(44);
    CHECK(!standby() && pinLatched() && sent.empty());
    CHECK(until([] { return airsense.asked >= 6; }, 40));
    CHECK(!standby());
}

CASE(test_a_dock_restarted_alone_asks_after_a_quiet_minute) {
    airsense.on = true;
    boot();
    run(59);
    CHECK(sent.empty() && pinLatched());
    CHECK(until([] { return airsense.asked >= 6; }, 10));
    CHECK(!standby());
}

CASE(test_a_dock_restarted_during_therapy_joins_it) {
    airsense.on = true;
    airsense.state = "Therapy";
    at(5, [] { airsense.event("ObstructiveApnea"); });  // no subscriber, so silent
    boot();
    run(120);
    CHECK(seconds() > 50);
}

CASE(test_only_a_power_on_may_wake_the_transceiver) {
    reset = ESP_RST_TASK_WDT;
    airsense.on = true;
    boot();
    run(1);
    lockedOut("reset");
    CHECK(sent.empty());
    CHECK(last("boot")["reset"] == int(ESP_RST_TASK_WDT));
}

CASE(test_no_start_without_a_plausible_supply) {
    supplyMv = 120;  // 12 V
    airsense.on = true;
    boot();
    run(10);
    lockedOut("supply");
    CHECK(sent.empty());
}

CASE(test_a_lost_acknowledgement_stops_for_good_and_says_so) {
    started();
    recording();
    airsense.deaf = true;
    CHECK(until([] { return standby(); }, 11));
    CHECK(sent.back().at > now() - 0.05);  // one frame, not repeated
    airsense.deaf = false;
    lockedOut("send-failed");
    CHECK(last("lockout")["fault"] != "none");
    CHECK(bodies("CDS1").size() >= 58);
}

static void trouble(void (*cause)(), const char* gate) {
    started();
    recording();
    cause();
    lockedOut(gate);
    CHECK(bodies("CDS1").size() >= 58);
}
// The chip gives up a frame that loses to a lower ID. That is no fault.
CASE(test_a_busy_bus_does_not_stop_a_night) {
    started();
    airsense.go("Therapy");
    double therapy = night(300);
    for (int i = 0; i < therapy / 0.05; ++i) { run(0.05); airsense.burst(95); }
    CHECK(!standby() && seconds() >= therapy - 3 && arbitrationsLost > 10);
    CHECK(last("lockout").isNull());
}
CASE(test_a_bus_that_never_gets_free_latches) { trouble([] { airsense.burst(5000); }, "send-failed"); }

// Then it may be the dock that spoils the other frame: stop at the first.
CASE(test_a_loss_with_a_bus_error_latches) {
    started();
    recording();
    spoilLosses = true;
    uint32_t before = arbitrationsLost;
    CHECK(until([=] { airsense.burst(8); return arbitrationsLost != before; }, 60));
    lockedOut("send-failed");
    CHECK(arbitrationsLost == before + 1);
}

CASE(test_nothing_heard_before_the_start_is_a_fault) {
    airsense.on = true;
    boot();
    run(30);
    can.rx_missed_count = can.rx_overrun_count = 1;
    raise(~0u);
    run(59);
    CHECK(!standby() && pinLatched() && sent.empty());  // the quiet minute starts over
    CHECK(until([] { return airsense.asked >= 6; }, 10));
}

CASE(test_bus_off_latches) { trouble([] { can.state = TWAI_STATE_BUS_OFF; }, "bus-off"); }
CASE(test_a_full_receive_queue_latches) { trouble([] { can.rx_missed_count = 1; }, "receive-loss"); }
CASE(test_errors_that_add_up_latch) { trouble([] { busError(96); }, "bus-errors"); }
CASE(test_a_held_line_latches) { trouble([] { heldDominant = true; }, "stuck-dominant"); }
CASE(test_a_dead_controller_latches) { trouble([] { can.state = TWAI_STATE_STOPPED; }, "controller"); }
CASE(test_holding_the_button_stops) {
    trouble([] { button = true; run(2.2); button = false; }, "button");
}

CASE(test_single_bus_errors_do_not_stop_a_night) {
    started();
    airsense.go("Therapy");
    for (int i = 0; i < 60; ++i) { run(1); busError(); }
    CHECK(!standby() && seconds() >= 57);
    CHECK(last("lockout").isNull());
}

CASE(test_lost_and_refused_replies_do_not_stop_a_night) {
    started();
    static int n = 0;
    airsense.answer = [](const string& body) -> string {
        if (++n % 3 == 0) return "";
        if (n % 3 == 1) return "-";
        JsonDocument d;
        deserializeJson(d, body);
        return R"({"jsonrpc":"1.0","id":)" + std::to_string(d["id"].as<int>()) + R"(,"error":{"code":-3,"message":"invented"}})";
    };
    airsense.go("Therapy");
    run(600);
    CHECK(!standby() && seconds() > 590);
    JsonDocument d = last("trouble");
    CHECK(d["timeouts"].as<int>() > 0 && d["refused"].as<int>() > 0 && d["fault"] == "none");
}

CASE(test_a_second_recorder_that_takes_the_stream_does_not_stop_a_night) {
    started();
    airsense.go("Therapy");
    for (int i = 0; i < 10; ++i) { run(30); airsense.taken(); }
    run(30);
    CHECK(!standby() && seconds() > 250);
    CHECK(last("trouble")["stalls"].as<int>() > 0 && last("lockout").isNull());
}

CASE(test_an_airsense_without_a_serial_is_still_recorded) {
    airsense.answer = [](const string& b) -> string { return b.find("SerialNumber") == string::npos ? "-" : ""; };
    airsense.powerUp(8);
    boot();
    run(30);
    airsense.go("Therapy");
    run(night(60));
    airsense.go("Standby");
    run(20);
    CHECK(bodies("CDS1").size() >= 57);
    CHECK(last("session")["identified"] == false);
}

CASE(test_an_airsense_without_a_serial_still_gets_uploads) {
    wifi.around["built-in"] = "built-in-pass";
    airsense.answer = [](const string& b) -> string { return b.find("SerialNumber") == string::npos ? "-" : ""; };
    airsense.powerUp(8);
    boot();
    CHECK(until([] { return dock::radio::canUpload(); }, 1200));
}

CASE(test_the_light_only_answers_the_button) {
    started();
    recording(30);
    airsense.deaf = true;
    run(300);
    CHECK(standby() && litAt < 0);  // not even for a lockout
    button = true;
    run(0.2);
    button = false;
    run(5);
    CHECK(litAt > now() - 2);       // slow blinks
    run(60);
    CHECK(litAt < now() - 50);
}

CASE(test_a_supply_dip_only_keeps_the_radio_off) {
    started();
    run(62);
    CHECK(wifi.started);  // idle since the start
    supplyMv = 222;       // 1.7 V down
    run(0.3);
    CHECK(!wifi.started);
    recording(120);
    CHECK(!standby());
    supplyMv = 239;
    airsense.go("Standby");
    CHECK(until([] { return wifi.started; }, 70));
}

CASE(test_wifi_keeps_to_its_limits) {
    wifi.around["built-in"] = "built-in-pass";
    airsense.cooling = 300;
    started();
    recording(120);
    CHECK(!wifi.inited);
    airsense.go("Standby");
    double from = now();
    CHECK(until([] { return wifi.started; }, 1000));
    CHECK(now() - from > 355 && now() - from < 370);  // heater off, then a minute
    CHECK(wifi.power == 28);
    CHECK(until([] { return dock::radio::canUpload(); }, 1000));
    CHECK(now() - from > 1195 && now() - from < 1210);  // 15 minutes
    CHECK(pushing);
    airsense.go("Therapy");
    CHECK(until([] { return !wifi.started; }, 0.05));
    CHECK(!dock::radio::canUpload());
    run(60);
    CHECK(!wifi.inited && !standby());
}

CASE(test_a_stalled_loop_loses_the_radio_and_then_the_bus) {
    started();
    run(62);
    CHECK(wifi.started);
    loopHang = 0.5;
    run(0.2);
    CHECK(!wifi.started && !standby());
    run(5);
    CHECK(!standby());
    loopHang = 2;
    run(1.5);
    lockedOut("protocol-stall");
}

CASE(test_no_upload_without_a_clock) {
    wifi.around["built-in"] = "built-in-pass";
    wifi.internet = false;
    started();
    run(1200);
    CHECK(wifi.up && !dock::radio::canUpload());
}

static void tap() { button = true; run(0.2); button = false; run(0.3); }
static const char* SAVE = R"({"ssid":"home","password":"home-pass"})";

CASE(test_setup_page_saves_one_network_and_closes) {
    started();
    tap();
    CHECK(!wifi.inited);  // a tap before the radio is allowed is not kept
    run(62);
    tap();
    run(12);
    CHECK(litAt > now() - 0.01);  // on for as long as setup is open
    CHECK(wifi.mode == WIFI_MODE_AP && wifi.ssid == "sim-dock-setup" && wifi.password == "setup-pass" && wifi.power <= 28);
    CHECK(http("GET", "/").body.find("<title>Dock Wi-Fi</title>") != string::npos);
    CHECK(http("GET", "/networks").body == R"({"limit":5,"names":[]})");
    CHECK(http("GET", "/networks", "", "evil.example").result == ESP_FAIL);
    CHECK(http("POST", "/", SAVE, "192.168.4.1", "http://evil.example").result == ESP_FAIL);
    CHECK(http("POST", "/", SAVE, "192.168.4.1", "http://192.168.4.1", "text/plain").result == ESP_FAIL);
    CHECK(http("POST", "/", "").result == ESP_FAIL);
    CHECK(http("POST", "/", string(641, 'x')).result == ESP_FAIL);
    CHECK(http("POST", "/", R"({"ssid":"home","password":"short"})").status == 400);
    CHECK(http("POST", "/forget", R"({"ssid":"home"})").status == 400);
    CHECK(nvs.empty());
    Answer saved = http("POST", "/", SAVE);
    CHECK(saved.status == 200 && saved.body == "Saved" && nvs.size() == 1);
    wifi.around["home"] = "home-pass";
    run(1);
    CHECK(!http("GET", "/").served);
    CHECK(until([] { return wifi.up; }, 10));
    CHECK(wifi.joins.back() == "home");
}

CASE(test_setup_page_never_shows_a_password_and_handles_a_full_list) {
    started();
    run(62);
    for (int i = 0; i < 5; ++i) {
        CHECK(until([] { return !http("GET", "/").served; }, 5));
        run(1);
        tap();
        CHECK(wifi.mode == WIFI_MODE_AP);
        CHECK(http("POST", "/", R"({"ssid":"net)" + std::to_string(i) + R"(","password":"invented-)" + std::to_string(i) + R"("})").status == 200);
        run(1);
    }
    run(1);
    tap();
    CHECK(http("POST", "/", SAVE).status == 409);
    string names = http("GET", "/networks").body;
    CHECK(names == R"({"limit":5,"names":["net4","net3","net2","net1","net0"]})");
    CHECK(http("POST", "/forget", R"({"ssid":"net2"})").status == 200);
    size_t joined = wifi.joins.size();
    CHECK(http("POST", "/", SAVE).status == 200);
    run(1);
    CHECK(until([=] { return wifi.joins.size() >= joined + 6; }, 200));
    CHECK((std::vector<string>(wifi.joins.begin() + joined, wifi.joins.begin() + joined + 6) ==
           std::vector<string>{"home", "net4", "net3", "net1", "net0", "built-in"}));
}

CASE(test_networks_are_tried_in_turn_until_one_answers) {
    dock::Networks list{};
    for (const char* name : {"old", "hotel", "home"}) {
        dock::Network n{};
        strcpy(n.ssid, name);
        strcpy(n.password, "invented-pass");
        CHECK(list.save(n));
    }
    nvs["network"].assign((const char*)&list, sizeof list);
    wifi.around["old"] = "invented-pass";
    started();
    CHECK(until([] { return wifi.up; }, 200));
    CHECK((wifi.joins == std::vector<string>{"home", "hotel", "old"}));
}

CASE(test_damaged_settings_do_not_block_setup) {
    nvs["network"] = "damaged";
    started();
    run(62);
    tap();
    CHECK(http("GET", "/networks").body == R"({"limit":5,"names":[]})");
    CHECK(http("POST", "/", SAVE).status == 200);
}

CASE(test_setup_closes_by_itself_and_for_therapy) {
    started();
    run(62);
    tap();
    CHECK(wifi.mode == WIFI_MODE_AP);
    CHECK(until([] { return wifi.mode != WIFI_MODE_AP; }, 185));
    CHECK(until([] { return wifi.mode == WIFI_MODE_NULL; }, 60));
    run(30);
    tap();
    CHECK(until([] { return wifi.mode == WIFI_MODE_AP; }, 5));
    airsense.go("Therapy");
    CHECK(until([] { return !wifi.started; }, 0.05));
    CHECK(http("GET", "/").result == ESP_FAIL);
    run(60);
    CHECK(!wifi.inited && !standby() && seconds() > 55);
}

CASE(test_a_radio_that_will_not_stop_is_asked_again) {
    started();
    run(62);
    CHECK(wifi.started);
    wifi.stuck = true;
    airsense.go("Therapy");
    run(1);
    CHECK(wifi.started);
    wifi.stuck = false;
    run(0.05);
    CHECK(!wifi.started);
}

CASE(test_a_dock_on_its_own_opens_setup_when_held) {
    boot();
    run(6);
    CHECK(!standby() && pinLatched());
    button = true;
    run(2.5);
    button = false;
    CHECK(until([] { return wifi.started; }, 70));
    CHECK(wifi.mode == WIFI_MODE_AP && sent.empty() && standby());
    CHECK(http("POST", "/", SAVE).status == 200);
    run(60);
    CHECK(wifi.joins.empty() && !wifi.started);  // never a station on this path
}

CASE(test_a_dock_on_its_own_for_a_while_still_opens_setup) {
    boot();
    run(120);
    CHECK(standby() && sent.size() == 1);  // one question, unanswered
    CHECK(!wifi.inited);
    button = true;
    run(2.5);
    button = false;
    CHECK(until([] { return wifi.started; }, 70));
    CHECK(wifi.mode == WIFI_MODE_AP);
}

CASE(test_a_card_put_in_late_gets_everything) {
    card.present = false;
    started();
    airsense.go("Therapy");
    run(120);
    CHECK(card.files.empty() && !standby());
    CHECK(store::status().queued > 100);
    card.present = true;
    run(30);
    airsense.go("Standby");
    run(5);
    CHECK(bodies("CDS1").size() >= 147);
    CHECK(!last("boot").isNull());
}

CASE(test_a_card_pulled_and_replaced_loses_nothing) {
    started();
    recording(100);
    card.present = false;
    run(60);
    CHECK(!standby());
    card.present = true;
    run(30);
    airsense.go("Standby");
    run(5);
    std::map<string, int> starts;
    for (auto& b : bodies("CDS1")) ++starts[b.substr(4, 8)];
    CHECK(starts.size() >= 187 && store::status().dropped == 0 && store::status().errors > 0);
}

CASE(test_card_errors_go_on_in_a_new_file) {
    started();
    recording(30);
    card.failWrites = true;
    run(20);
    card.failWrites = false;
    run(30);
    airsense.go("Standby");
    run(5);
    std::map<string, int> starts;
    for (auto& b : bodies("CDS1")) ++starts[b.substr(4, 8)];
    CHECK(starts.size() >= 77 && card.synced.size() >= 2);
}

CASE(test_a_card_that_hangs_only_delays) {
    started();
    airsense.go("Therapy");
    card.hang = 12;
    run(60);
    airsense.go("Standby");
    run(5);
    CHECK(!standby() && bodies("CDS1").size() >= 57);
}

CASE(test_a_power_cut_costs_seconds) {
    started();
    recording(300);
    CHECK(bodies("CDS1").size() + 12 >= seconds());
}

CASE(test_files_change_every_hour) {
    started();
    recording(3700);
    CHECK(card.files.size() == 2 && last("lockout").isNull());
}

// ---- fault reports

static JsonDocument reported(size_t n = 0) {
    JsonDocument d;
    CHECK(reports().size() > n && !deserializeJson(d, reports()[n]));
    return d;
}
// Runs to the end and adds up the time with the radio on.
static double wifiSeconds(double s) {
    int on = 0;
    for (int i = 0; i < s * 10; ++i) { run(0.1); on += wifi.inited; }
    return on / 10.0;
}
// Counts the blinks between two long pauses.
static int blinks() {
    CHECK(until([] { return litAt < now() - 1; }, 5));
    CHECK(until([] { return litAt > now() - 0.002; }, 5));
    int count = 1;
    for (double last = now();; run(0.002)) {
        if (litAt > now() - 0.003) {
            if (now() - last > 0.1) ++count;
            last = now();
        } else if (now() - last > 1) return count;
    }
}
static void home() { wifi.around["built-in"] = "built-in-pass"; }

CASE(test_a_fault_in_therapy_is_reported_at_once) {
    home();
    started();
    recording(400);
    busError(96);
    CHECK(until([] { return standby(); }, 1));
    double from = now();
    size_t frames = sent.size();
    bool asleep = true;
    CHECK(until([&] { asleep = asleep && standby(); return !reports().empty(); }, 120));
    CHECK(now() - from < 75 && asleep && wifi.power == 28);
    run(0.2);
    CHECK(!wifi.inited);  // off again as soon as it is sent
    JsonDocument d = reported();
    CHECK(d["why"] == "lockout" && d["type"] == "bus" && d["gate"] == "bus-errors" && d["machineMs"].as<uint64_t>());
    for (auto& s : reports()) CHECK(s.find(airsense.serial) == string::npos);
    CHECK(wifiSeconds(3600) == 0);
    skip(12);
    CHECK(reports().size() == 1 && sent.size() == frames && standby() && !wifi.inited);
    CHECK(litAt < 0);
    tap();
    CHECK(blinks() == 2);
}

CASE(test_a_report_waits_out_the_start_of_therapy) {
    home();
    started();
    run(400);
    airsense.go("Therapy");
    run(5);
    airsense.deaf = true;
    CHECK(until([] { return standby(); }, 20));
    CHECK(wifiSeconds(270) == 0);
    CHECK(until([] { return !reports().empty(); }, 60));
    CHECK(reported()["gate"] == "send-failed");
}

CASE(test_a_report_gives_up_after_three_short_tries) {
    started();  // no network to join
    recording(400);
    busError(96);
    run(1);
    double from = now();
    CHECK(until([] { return wifi.started; }, 100));
    double first = now();
    CHECK(until([] { return !wifi.inited; }, 31));
    CHECK(until([] { return wifi.started; }, 1000) && now() - first > 899 && now() - first < 902);
    double on = wifiSeconds(3600);
    CHECK(on > 39 && on < 62);  // two more tries, of one or two joins
    // By itself only 12 hours later, and not through the next night.
    skip(11.95 - (now() - from) / 3600);
    CHECK(litAt < 0);
    CHECK(until([] { return litAt > 0; }, 600));
    CHECK(blinks() == 2);
    skip(20.05 - (now() - from) / 3600);
    double dark = now();
    run(60);
    skip(15);
    CHECK(litAt < dark - 1);
    CHECK(until([] { return litAt > now() - 1; }, 3600));
    CHECK(wifiSeconds(600) == 0);
}

CASE(test_a_report_is_sent_when_the_network_comes_back) {
    started();
    recording(400);
    busError(96);
    run(300);
    CHECK(!wifi.inited && reports().empty());
    home();
    CHECK(until([] { return !reports().empty(); }, 900));
    skip(13);
    CHECK(litAt < 0 && reports().size() == 1);
}

CASE(test_a_report_needs_a_steady_supply) {
    home();
    started();
    recording(400);
    busError(96);
    supplyMv = 222;
    CHECK(wifiSeconds(1800) == 0);
    supplyMv = 239;
    CHECK(wifiSeconds(58) == 0);
    cloud.takes = 8;
    CHECK(until([] { return wifi.up; }, 20));
    supplyMv = 222;
    CHECK(until([] { return !wifi.started; }, 0.2));
    supplyMv = 239;
    CHECK(wifiSeconds(800) == 0 && reports().empty());
    cloud.takes = 0.3;
    CHECK(until([] { return !reports().empty(); }, 120));
}

CASE(test_a_missing_card_is_reported_and_recording_goes_on) {
    home();
    started();
    airsense.go("Therapy");
    run(100);
    card.present = false;
    CHECK(wifiSeconds(195) == 0);
    CHECK(until([] { return wifi.up; }, 20));
    CHECK(!dock::radio::canUpload());
    CHECK(until([] { return !reports().empty(); }, 20));
    JsonDocument d = reported();
    CHECK(d["why"] == "fault" && d["type"] == "card" && d["cardOk"] == false && d["gate"] == "none");
    CHECK(wifiSeconds(3600) < 1 && reports().size() == 1 && !standby());
    card.present = true;
    run(30);
    airsense.go("Standby");
    run(5);
    CHECK(bodies("CDS1").size() >= 3900);
    CHECK(last("session")["gaps"] == 0 && last("lockout").isNull());
}

CASE(test_short_card_trouble_is_not_reported) {
    home();
    started();
    airsense.go("Therapy");
    run(400);
    card.present = false;
    run(40);
    card.present = true;
    CHECK(wifiSeconds(1200) == 0 && reports().empty());
}

CASE(test_a_low_supply_is_reported_once_it_is_steady) {
    home();
    started();
    recording(400);
    supplyMv = 222;
    CHECK(wifiSeconds(600) == 0);
    supplyMv = 239;
    CHECK(until([] { return !reports().empty(); }, 75));
    CHECK(reported()["type"] == "supply" && reported()["mv"].as<int>() < 225 && !standby());
}

CASE(test_a_start_of_therapy_ends_a_report) {
    home();
    cloud.up = false;
    card.present = false;
    started();
    run(290);
    CHECK(until([] { return dock::radio::canReport(); }, 30));
    airsense.go("Therapy");
    CHECK(until([] { return !wifi.started; }, 0.05));
    CHECK(wifiSeconds(295) == 0);
}

CASE(test_piled_up_messages_end_a_report) {
    home();
    cloud.up = false;
    card.present = false;
    airsense.on = true;
    started();
    airsense.go("Therapy");
    CHECK(until([] { return dock::radio::canReport(); }, 400));
    unread = 100;
    CHECK(until([] { return !wifi.started; }, 0.1));
    unread = 0;
    CHECK(wifiSeconds(800) == 0 && !standby());
}

CASE(test_a_lockout_goes_before_a_card_report) {
    home();
    cloud.up = false;
    card.present = false;
    started();
    airsense.go("Therapy");
    CHECK(until([] { return dock::radio::canReport(); }, 400));
    run(2);
    busError(96);
    CHECK(until([] { return standby() && !wifi.started; }, 0.1));
    cloud.up = true;
    run(2000);
    CHECK(reports().size() == 1 && reported()["type"] == "bus");
}

CASE(test_a_lost_answer_does_not_store_a_report_twice) {
    home();
    cloud.loseAnswer = true;
    started();
    recording(400);
    busError(96);
    run(1200);
    CHECK(reports().size() == 1 && cloud.files.size() == 1 && litAt < 0);
    skip(12);
    CHECK(litAt < 0);  // the dock knows that it arrived
}

CASE(test_a_refused_report_lights_up_later) {
    home();
    cloud.refuses = 401;
    started();
    recording(400);
    busError(96);
    run(3600);
    CHECK(reports().empty() && cloud.requests < 30);
    skip(11.5);
    CHECK(litAt > now() - 3);
}

CASE(test_a_restart_by_itself_is_reported_up_to_three_times) {
    home();
    reset = ESP_RST_PANIC;
    boot();
    CHECK(wifiSeconds(299) == 0 && standby());
    CHECK(until([] { return !reports().empty(); }, 20));
    CHECK(reported()["gate"] == "reset" && reported()["type"] == "dock" && keptTries() == 1);
}
CASE(test_a_dock_that_keeps_restarting_gives_up) {
    home();
    keptTries() = 3;
    reset = ESP_RST_PANIC;
    boot();
    CHECK(wifiSeconds(1800) == 0);
}
CASE(test_a_brownout_keeps_the_radio_off) {
    home();
    reset = ESP_RST_BROWNOUT;
    boot();
    CHECK(wifiSeconds(1800) == 0);
    tap();
    CHECK(blinks() == 2);
}

CASE(test_a_dock_stopped_by_hand_or_alone_reports_nothing) {
    home();
    started();
    button = true;
    run(2.5);
    button = false;
    run(10);
    double dark = now();
    CHECK(standby() && wifiSeconds(1800) == 0);
    skip(12);
    CHECK(litAt < dark && !wifi.inited);
}
CASE(test_a_can_error_ends_a_report_but_not_the_night) {
    home();
    cloud.up = false;
    card.present = false;
    started();
    airsense.go("Therapy");
    CHECK(until([] { return dock::radio::canReport(); }, 400));
    busError();
    CHECK(until([] { return !wifi.started; }, 0.1));
    CHECK(wifiSeconds(800) == 0 && !standby());
}

CASE(test_a_report_does_not_mix_with_uploads_or_setup) {
    home();
    cloud.up = false;
    started();
    CHECK(until([] { return dock::radio::canUpload(); }, 1000));
    CHECK(!dock::radio::canReport());
    card.present = false;
    CHECK(until([] { return dock::radio::canReport(); }, 70));
    CHECK(!dock::radio::canUpload());
    tap();
    CHECK(wifi.mode == WIFI_MODE_AP && !dock::radio::canReport());
    airsense.go("Ramp");  // not standby, so no setup
    CHECK(until([] { return wifi.mode != WIFI_MODE_AP; }, 0.1));
    CHECK(until([] { return dock::radio::canReport(); }, 5));
    tap();
    CHECK(wifi.mode != WIFI_MODE_AP);
}

CASE(test_a_report_first_tries_the_network_that_worked) {
    dock::Networks list{};
    for (const char* name : {"home", "hotel", "office", "phone"}) {
        dock::Network n{};
        strcpy(n.ssid, name);
        strcpy(n.password, "invented-pass");
        CHECK(list.save(n));
    }
    nvs["network"].assign((const char*)&list, sizeof list);
    wifi.around["home"] = "invented-pass";
    started();
    CHECK(until([] { return wifi.up; }, 200));
    recording(400);
    size_t joined = wifi.joins.size();
    busError(96);
    CHECK(until([] { return !reports().empty(); }, 10));
    CHECK(wifi.joins.size() == joined + 1);
}

CASE(test_every_saved_network_gets_its_turn_for_a_report) {
    dock::Networks list{};
    for (const char* name : {"home", "office", "hotel"}) {
        dock::Network n{};
        strcpy(n.ssid, name);
        strcpy(n.password, "invented-pass");
        CHECK(list.save(n));
    }
    nvs["network"].assign((const char*)&list, sizeof list);
    wifi.around["home"] = "invented-pass";
    reset = ESP_RST_PANIC;
    boot();
    CHECK(until([] { return !reports().empty(); }, 1300));
}

CASE(test_a_report_does_not_wait_for_an_earlier_join) {
    home();
    started();
    CHECK(until([] { return wifi.up; }, 70));
    run(300);
    airsense.cooling = 0;
    airsense.go("Ramp");
    run(1);
    airsense.go("Standby");
    CHECK(until([] { return wifi.up; }, 70));
    busError(96);
    CHECK(until([] { return !reports().empty(); }, 10));
}

// The radio task may see no pause between standby and a report. That depends
// on the moment within the main loop's 20 ms.
static double moment = 0;
static void reportRightAfterStandby() {
    dock::Networks list{};
    for (const char* name : {"phone", "office", "home"}) {
        dock::Network n{};
        strcpy(n.ssid, name);
        strcpy(n.password, "invented-pass");
        CHECK(list.save(n));
    }
    nvs["network"].assign((const char*)&list, sizeof list);
    wifi.around["home"] = "invented-pass";
    started();
    CHECK(until([] { return wifi.up; }, 200));
    run(300);
    run(moment);
    busError(96);
    CHECK(until([] { return !reports().empty(); }, 10));
}
static void test_a_report_right_after_standby_joins_the_same_network() {
    for (moment = 0; moment < 0.02; moment += 0.006)
        TEST_ASSERT_EQUAL(0, isolated("report right after standby", reportRightAfterStandby));
}

CASE(test_no_wifi_for_a_report_without_a_server) {
    home();
    noServer = true;
    started();
    recording(400);
    busError(96);
    CHECK(wifiSeconds(1900) == 0 && standby());
    skip(12);
    CHECK(litAt > now() - 3);  // it could not be sent
}

CASE(test_a_hold_also_ends_a_card_report) {
    home();
    cloud.up = false;
    card.present = false;
    started();
    CHECK(until([] { return dock::radio::canReport(); }, 400));
    button = true;
    run(2.5);
    button = false;
    CHECK(standby() && !wifi.started);
    cloud.up = true;
    CHECK(wifiSeconds(1800) == 0 && reports().empty());
}
CASE(test_a_dock_powered_on_a_desk_reports_nothing) {
    home();
    boot();
    CHECK(wifiSeconds(1800) == 0 && standby());
    skip(12);
    CHECK(litAt < 0 && !wifi.inited);
}

CASE(test_the_light_counts_out_what_is_wrong) {
    started();
    tap();
    CHECK(blinks() == 1);
    run(10);
    uploadFails = true;
    tap();
    CHECK(blinks() == 4);
    run(10);
    card.present = false;
    run(10);
    tap();
    CHECK(blinks() == 3);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_a_night_from_power_up_to_the_card);
    RUN_TEST(test_therapy_stopped_and_started_again_is_recorded_each_time);
    RUN_TEST(test_waits_for_an_airsense_that_starts_late);
    RUN_TEST(test_a_dock_restarted_alone_asks_after_a_quiet_minute);
    RUN_TEST(test_a_dock_restarted_during_therapy_joins_it);
    RUN_TEST(test_only_a_power_on_may_wake_the_transceiver);
    RUN_TEST(test_no_start_without_a_plausible_supply);
    RUN_TEST(test_a_lost_acknowledgement_stops_for_good_and_says_so);
    RUN_TEST(test_a_busy_bus_does_not_stop_a_night);
    RUN_TEST(test_a_bus_that_never_gets_free_latches);
    RUN_TEST(test_a_loss_with_a_bus_error_latches);
    RUN_TEST(test_nothing_heard_before_the_start_is_a_fault);
    RUN_TEST(test_bus_off_latches);
    RUN_TEST(test_a_full_receive_queue_latches);
    RUN_TEST(test_errors_that_add_up_latch);
    RUN_TEST(test_a_held_line_latches);
    RUN_TEST(test_a_dead_controller_latches);
    RUN_TEST(test_holding_the_button_stops);
    RUN_TEST(test_single_bus_errors_do_not_stop_a_night);
    RUN_TEST(test_lost_and_refused_replies_do_not_stop_a_night);
    RUN_TEST(test_a_second_recorder_that_takes_the_stream_does_not_stop_a_night);
    RUN_TEST(test_an_airsense_without_a_serial_is_still_recorded);
    RUN_TEST(test_an_airsense_without_a_serial_still_gets_uploads);
    RUN_TEST(test_the_light_only_answers_the_button);
    RUN_TEST(test_a_supply_dip_only_keeps_the_radio_off);
    RUN_TEST(test_wifi_keeps_to_its_limits);
    RUN_TEST(test_a_stalled_loop_loses_the_radio_and_then_the_bus);
    RUN_TEST(test_no_upload_without_a_clock);
    RUN_TEST(test_setup_page_saves_one_network_and_closes);
    RUN_TEST(test_setup_page_never_shows_a_password_and_handles_a_full_list);
    RUN_TEST(test_networks_are_tried_in_turn_until_one_answers);
    RUN_TEST(test_damaged_settings_do_not_block_setup);
    RUN_TEST(test_setup_closes_by_itself_and_for_therapy);
    RUN_TEST(test_a_radio_that_will_not_stop_is_asked_again);
    RUN_TEST(test_a_dock_on_its_own_opens_setup_when_held);
    RUN_TEST(test_a_dock_on_its_own_for_a_while_still_opens_setup);
    RUN_TEST(test_a_card_put_in_late_gets_everything);
    RUN_TEST(test_a_card_pulled_and_replaced_loses_nothing);
    RUN_TEST(test_card_errors_go_on_in_a_new_file);
    RUN_TEST(test_a_card_that_hangs_only_delays);
    RUN_TEST(test_a_power_cut_costs_seconds);
    RUN_TEST(test_files_change_every_hour);
    RUN_TEST(test_a_fault_in_therapy_is_reported_at_once);
    RUN_TEST(test_a_report_waits_out_the_start_of_therapy);
    RUN_TEST(test_a_report_gives_up_after_three_short_tries);
    RUN_TEST(test_a_report_is_sent_when_the_network_comes_back);
    RUN_TEST(test_a_report_needs_a_steady_supply);
    RUN_TEST(test_a_missing_card_is_reported_and_recording_goes_on);
    RUN_TEST(test_short_card_trouble_is_not_reported);
    RUN_TEST(test_a_low_supply_is_reported_once_it_is_steady);
    RUN_TEST(test_a_start_of_therapy_ends_a_report);
    RUN_TEST(test_piled_up_messages_end_a_report);
    RUN_TEST(test_a_lockout_goes_before_a_card_report);
    RUN_TEST(test_a_lost_answer_does_not_store_a_report_twice);
    RUN_TEST(test_a_refused_report_lights_up_later);
    RUN_TEST(test_a_restart_by_itself_is_reported_up_to_three_times);
    RUN_TEST(test_a_dock_that_keeps_restarting_gives_up);
    RUN_TEST(test_a_brownout_keeps_the_radio_off);
    RUN_TEST(test_a_dock_stopped_by_hand_or_alone_reports_nothing);
    RUN_TEST(test_a_can_error_ends_a_report_but_not_the_night);
    RUN_TEST(test_a_report_does_not_mix_with_uploads_or_setup);
    RUN_TEST(test_a_report_first_tries_the_network_that_worked);
    RUN_TEST(test_every_saved_network_gets_its_turn_for_a_report);
    RUN_TEST(test_a_report_does_not_wait_for_an_earlier_join);
    RUN_TEST(test_a_report_right_after_standby_joins_the_same_network);
    RUN_TEST(test_no_wifi_for_a_report_without_a_server);
    RUN_TEST(test_a_hold_also_ends_a_card_report);
    RUN_TEST(test_a_dock_powered_on_a_desk_reports_nothing);
    RUN_TEST(test_the_light_counts_out_what_is_wrong);
    return UNITY_END();
}
