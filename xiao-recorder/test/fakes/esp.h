// Just enough of Arduino and ESP-IDF to run the dock's own sources on a PC.
// Every other header here only includes this one. Behaviour is in
// test_dock_sim/sim.cpp. It is a model: it proves the dock's decisions, not
// the timing of the real chip, bus or card.
#pragma once

#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <string>

typedef int esp_err_t;
enum { ESP_FAIL = -1, ESP_OK = 0, ESP_ERR_INVALID_STATE = 0x103, ESP_ERR_TIMEOUT = 0x107 };

// ---- FreeRTOS
typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef struct SimTask* TaskHandle_t;
typedef struct SimQueue* QueueHandle_t;
typedef struct SimQueue* SemaphoreHandle_t;
struct StaticQueue_t {};
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
constexpr TickType_t portMAX_DELAY = UINT32_MAX;
constexpr BaseType_t pdFALSE = 0, pdTRUE = 1, pdPASS = 1;
BaseType_t xTaskCreatePinnedToCore(void (*fn)(void*), const char* name, uint32_t stack, void* arg,
                                   int priority, TaskHandle_t* out, int core);
void vTaskDelete(TaskHandle_t);
void vTaskDelay(TickType_t);
void vTaskPrioritySet(TaskHandle_t, int priority);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t);
void xTaskNotifyGive(TaskHandle_t);
QueueHandle_t xQueueCreateStatic(uint32_t depth, uint32_t size, uint8_t* slots, StaticQueue_t*);
BaseType_t xQueueSend(QueueHandle_t, const void* item, TickType_t);
BaseType_t xQueueReceive(QueueHandle_t, void* item, TickType_t);
uint32_t uxQueueMessagesWaiting(QueueHandle_t);
SemaphoreHandle_t xSemaphoreCreateMutex();
BaseType_t xSemaphoreTake(SemaphoreHandle_t, TickType_t);
BaseType_t xSemaphoreGive(SemaphoreHandle_t);

// ---- system
enum esp_reset_reason_t { ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_EXT, ESP_RST_SW, ESP_RST_PANIC, ESP_RST_TASK_WDT = 6, ESP_RST_BROWNOUT = 9 };
#define RTC_NOINIT_ATTR
esp_reset_reason_t esp_reset_reason();
esp_err_t esp_register_shutdown_handler(void (*)());
esp_err_t esp_task_wdt_init(uint32_t seconds, bool panic);
esp_err_t esp_task_wdt_add(TaskHandle_t);
esp_err_t esp_task_wdt_reset();
int64_t esp_timer_get_time();
uint32_t esp_random();
bool psramFound();
void* ps_malloc(size_t);

// ---- Arduino
typedef std::string String;
enum { LOW, HIGH };
enum { INPUT = 1, OUTPUT = 3, INPUT_PULLUP = 5 };
enum adc_attenuation_t { ADC_0db };
constexpr int LED_BUILTIN = 21;
uint32_t millis();
void delay(uint32_t ms);
void delayMicroseconds(uint32_t us);
void pinMode(int pin, int mode);
void digitalWrite(int pin, int level);
int digitalRead(int pin);
void analogSetPinAttenuation(int pin, adc_attenuation_t);
uint32_t analogReadMilliVolts(int pin);
void configTime(long gmt, int dst, const char* server, const char* second);
struct SimSerial {
    void begin(int) {}
    void setTxTimeoutMs(int) {}
    int printf(const char* format, ...) __attribute__((format(printf, 2, 3)));
};
extern SimSerial Serial;

// ---- pins, pulse counter
typedef int gpio_num_t;
constexpr gpio_num_t GPIO_NUM_3 = 3, GPIO_NUM_5 = 5, GPIO_NUM_6 = 6;
enum gpio_mode_t { GPIO_MODE_INPUT = 1, GPIO_MODE_INPUT_OUTPUT = 3 };
struct gpio_config_t { uint64_t pin_bit_mask; gpio_mode_t mode; int pull_up_en, pull_down_en, intr_type; };
esp_err_t gpio_config(const gpio_config_t*);
esp_err_t gpio_set_level(gpio_num_t, uint32_t);
esp_err_t gpio_set_direction(gpio_num_t, gpio_mode_t);
int gpio_get_level(gpio_num_t);
struct SimGpio { struct { uint32_t func_sel : 9, inv_sel : 1, oen_sel : 1, oen_inv_sel : 1; } func_out_sel_cfg[49]; };
extern SimGpio GPIO;
constexpr uint32_t TWAI_TX_IDX = 116, SIG_GPIO_OUT_IDX = 256;
void esp_rom_gpio_connect_out_signal(uint32_t pin, uint32_t signal, bool invert, bool enableInvert);

enum { PCNT_UNIT_0, PCNT_CHANNEL_0 = 0, PCNT_PIN_NOT_USED = -1, PCNT_COUNT_DIS = 0, PCNT_COUNT_INC = 1, PCNT_MODE_KEEP = 0 };
struct pcnt_config_t {
    int pulse_gpio_num, ctrl_gpio_num, lctrl_mode, hctrl_mode, pos_mode, neg_mode;
    int16_t counter_h_lim, counter_l_lim;
    int unit, channel;
};
esp_err_t pcnt_unit_config(const pcnt_config_t*);
esp_err_t pcnt_counter_resume(int unit);
esp_err_t pcnt_counter_clear(int unit);
esp_err_t pcnt_get_counter_value(int unit, int16_t*);

// ---- TWAI
enum twai_mode_t { TWAI_MODE_NORMAL, TWAI_MODE_NO_ACK, TWAI_MODE_LISTEN_ONLY };
enum twai_state_t { TWAI_STATE_STOPPED, TWAI_STATE_RUNNING, TWAI_STATE_BUS_OFF, TWAI_STATE_RECOVERING };
enum : uint32_t {
    TWAI_ALERT_TX_SUCCESS = 1 << 1, TWAI_ALERT_ERR_PASS = 1 << 5, TWAI_ALERT_ABOVE_ERR_WARN = 1 << 6,
    TWAI_ALERT_BUS_ERROR = 1 << 7, TWAI_ALERT_TX_FAILED = 1 << 9, TWAI_ALERT_RX_QUEUE_FULL = 1 << 10,
    TWAI_ALERT_BUS_OFF = 1 << 12, TWAI_ALERT_RX_FIFO_OVERRUN = 1 << 13, TWAI_ALERT_TX_RETRIED = 1 << 14,
    TWAI_ALERT_PERIPH_RESET = 1 << 15
};
constexpr uint32_t TWAI_MSG_FLAG_SS = 4;
struct twai_general_config_t { twai_mode_t mode; int tx_io, rx_io; uint32_t tx_queue_len, rx_queue_len, alerts_enabled; };
struct twai_timing_config_t { uint32_t bitrate; };
struct twai_filter_config_t { uint32_t mask; };
#define TWAI_GENERAL_CONFIG_DEFAULT(tx, rx, mode) {mode, tx, rx, 5, 5, 0}
#define TWAI_TIMING_CONFIG_1MBITS() {1000000}
#define TWAI_FILTER_CONFIG_ACCEPT_ALL() {0xffffffff}
struct twai_message_t {
    union {
        struct { uint32_t extd : 1, rtr : 1, ss : 1, self : 1, dlc_non_comp : 1, reserved : 27; };
        uint32_t flags;
    };
    uint32_t identifier;
    uint8_t data_length_code, data[8];
};
struct twai_status_info_t {
    twai_state_t state;
    uint32_t msgs_to_tx, msgs_to_rx, tx_error_counter, rx_error_counter, tx_failed_count,
        rx_missed_count, rx_overrun_count, arb_lost_count, bus_error_count;
};
esp_err_t twai_driver_install(const twai_general_config_t*, const twai_timing_config_t*, const twai_filter_config_t*);
esp_err_t twai_driver_uninstall();
esp_err_t twai_start();
esp_err_t twai_stop();
esp_err_t twai_receive(twai_message_t*, TickType_t);
esp_err_t twai_transmit(const twai_message_t*, TickType_t);
esp_err_t twai_read_alerts(uint32_t*, TickType_t);
esp_err_t twai_get_status_info(twai_status_info_t*);

// ---- card
struct SimSpi { void begin(int, int, int, int) {} void end() {} };
extern SimSpi SPI;
struct SimSd {
    bool begin(int cs, SimSpi&, uint32_t hz, const char* at, int files, bool format);
    void end();
    uint64_t totalBytes(), usedBytes();
};
extern SimSd SD;

// ---- Wi-Fi, time, stored settings, web server
enum wifi_mode_t { WIFI_MODE_NULL, WIFI_MODE_STA, WIFI_MODE_AP };
enum wifi_interface_t { WIFI_IF_STA, WIFI_IF_AP };
enum { WIFI_AUTH_OPEN, WIFI_AUTH_WPA2_PSK = 3, WIFI_CIPHER_TYPE_CCMP = 4, WIFI_STORAGE_RAM = 1 };
struct wifi_config_t {
    struct { uint8_t ssid[32], password[64]; struct { int authmode; } threshold; } sta;
    struct { uint8_t ssid[32], password[64]; uint8_t ssid_len, channel, max_connection; int authmode, pairwise_cipher; } ap;
};
struct wifi_init_config_t { int unused; };
#define WIFI_INIT_CONFIG_DEFAULT() {0}
esp_err_t esp_wifi_init(const wifi_init_config_t*);
esp_err_t esp_wifi_deinit();
esp_err_t esp_wifi_set_storage(int);
esp_err_t esp_wifi_set_mode(wifi_mode_t);
esp_err_t esp_wifi_set_config(wifi_interface_t, wifi_config_t*);
esp_err_t esp_wifi_start();
esp_err_t esp_wifi_stop();
esp_err_t esp_wifi_connect();
esp_err_t esp_wifi_set_max_tx_power(int8_t);
esp_err_t esp_wifi_get_max_tx_power(int8_t*);
struct esp_netif_t { int unused; };
struct esp_netif_ip_info_t { struct { uint32_t addr; } ip; };
esp_err_t esp_netif_init();
esp_err_t esp_event_loop_create_default();
esp_netif_t* esp_netif_create_default_wifi_sta();
esp_netif_t* esp_netif_create_default_wifi_ap();
esp_err_t esp_netif_set_hostname(esp_netif_t*, const char*);
bool esp_netif_is_netif_up(esp_netif_t*);
esp_err_t esp_netif_get_ip_info(esp_netif_t*, esp_netif_ip_info_t*);
void sntp_set_time_sync_notification_cb(void (*)(timeval*));
int simTimeOfDay(timeval*);
#define gettimeofday(tv, zone) simTimeOfDay(tv)

class Preferences {
  public:
    bool begin(const char* space, bool readOnly);
    void end() {}
    bool isKey(const char* key);
    size_t getBytes(const char* key, void* out, size_t size);
    size_t putBytes(const char* key, const void* data, size_t size);
  private:
    bool readOnly_ = true;
};

typedef struct SimServer* httpd_handle_t;
enum httpd_method_t { HTTP_GET = 1, HTTP_POST = 3 };
enum httpd_err_code_t { HTTPD_500_INTERNAL_SERVER_ERROR = 500, HTTPD_400_BAD_REQUEST = 400 };
struct httpd_req_t { int method; const char* uri; size_t content_len; void* sim; };
struct httpd_uri_t { const char* uri; httpd_method_t method; esp_err_t (*handler)(httpd_req_t*); void* user_ctx; };
struct httpd_config_t { size_t stack_size; int task_priority, recv_wait_timeout, send_wait_timeout; bool lru_purge_enable; };
#define HTTPD_DEFAULT_CONFIG() {4096, 5, 5, 5, false}
esp_err_t httpd_start(httpd_handle_t*, const httpd_config_t*);
esp_err_t httpd_stop(httpd_handle_t);
esp_err_t httpd_register_uri_handler(httpd_handle_t, const httpd_uri_t*);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t*, const char* name, char* out, size_t size);
int httpd_req_recv(httpd_req_t*, char* out, size_t size);
esp_err_t httpd_resp_set_hdr(httpd_req_t*, const char*, const char*);
esp_err_t httpd_resp_set_type(httpd_req_t*, const char*);
esp_err_t httpd_resp_set_status(httpd_req_t*, const char*);
esp_err_t httpd_resp_sendstr(httpd_req_t*, const char*);
esp_err_t httpd_resp_send_err(httpd_req_t*, httpd_err_code_t, const char*);

typedef struct SimClient* esp_http_client_handle_t;
enum esp_http_client_event_id_t { HTTP_EVENT_ERROR, HTTP_EVENT_ON_DATA = 5 };
enum esp_http_client_method_t { HTTP_METHOD_GET, HTTP_METHOD_POST };
struct esp_http_client_event_t { esp_http_client_event_id_t event_id; void* data; int data_len; };
struct esp_http_client_config_t {
    const char* url;
    esp_http_client_method_t method;
    int timeout_ms;
    bool disable_auto_redirect;
    esp_err_t (*event_handler)(esp_http_client_event_t*);
    esp_err_t (*crt_bundle_attach)(void*);
};
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t*);
esp_err_t esp_http_client_set_header(esp_http_client_handle_t, const char* name, const char* value);
esp_err_t esp_http_client_set_url(esp_http_client_handle_t, const char*);
esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t, const char* data, int size);
esp_err_t esp_http_client_perform(esp_http_client_handle_t);
int esp_http_client_get_status_code(esp_http_client_handle_t);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t);
