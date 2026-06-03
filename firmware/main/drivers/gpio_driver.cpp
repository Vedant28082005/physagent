#include "driver_registry.h"
#include "hal_gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include <cstring>

static const char *TAG = "gpio_drv";

// ── tool: gpio_configure ─────────────────────────────────────────────────────

static cJSON *t_gpio_configure(cJSON *a)
{
    cJSON *j_pin  = cJSON_GetObjectItem(a, "pin");
    cJSON *j_mode = cJSON_GetObjectItem(a, "mode");
    cJSON *j_pull = cJSON_GetObjectItem(a, "pull");
    if (!j_pin || !j_mode) return nullptr;

    int         pin    = (int)j_pin->valuedouble;
    const char *mode_s = j_mode->valuestring ? j_mode->valuestring : "OUTPUT";
    const char *pull_s = (j_pull && j_pull->valuestring) ? j_pull->valuestring : "NONE";

    GpioMode mode = GpioMode::OUTPUT;
    if      (strcmp(mode_s, "INPUT")        == 0) mode = GpioMode::INPUT;
    else if (strcmp(mode_s, "INPUT_OUTPUT") == 0) mode = GpioMode::INPUT_OUTPUT;

    GpioPull pull = GpioPull::NONE;
    if      (strcmp(pull_s, "UP")   == 0) pull = GpioPull::UP;
    else if (strcmp(pull_s, "DOWN") == 0) pull = GpioPull::DOWN;

    esp_err_t ret = hal_gpio_configure(pin, mode, pull);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "pin",  pin);
    cJSON_AddStringToObject(r, "mode", mode_s);
    cJSON_AddStringToObject(r, "pull", pull_s);
    return r;
}

// ── tool: gpio_write ─────────────────────────────────────────────────────────

static cJSON *t_gpio_write(cJSON *a)
{
    cJSON *j_pin   = cJSON_GetObjectItem(a, "pin");
    cJSON *j_level = cJSON_GetObjectItem(a, "level");
    if (!j_pin || !j_level) return nullptr;

    int pin   = (int)j_pin->valuedouble;
    int level = (int)j_level->valuedouble;

    esp_err_t ret = hal_gpio_write(pin, level);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "pin",   pin);
    cJSON_AddNumberToObject(r, "level", level);
    cJSON_AddNumberToObject(r, "timestamp_ms",
        (double)xTaskGetTickCount() * portTICK_PERIOD_MS);
    return r;
}

// ── tool: gpio_read ──────────────────────────────────────────────────────────

static cJSON *t_gpio_read(cJSON *a)
{
    cJSON *j_pin = cJSON_GetObjectItem(a, "pin");
    if (!j_pin) return nullptr;

    int pin   = (int)j_pin->valuedouble;
    int level = hal_gpio_read(pin);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "pin",   pin);
    cJSON_AddNumberToObject(r, "level", level);
    cJSON_AddNumberToObject(r, "timestamp_ms",
        (double)xTaskGetTickCount() * portTICK_PERIOD_MS);
    return r;
}

// ── GPIO interrupt event buffer ─────────────────────────────────────────────
//
// New in Sprint 1 — Tier 1 capability #1.
//
// Design: ISR posts via hal_gpio_set_interrupt's worker callback into a
// per-pin ring buffer. Polling clients call gpio_events(pin) to drain.
// This stays MCP-compatible (request-response) without needing a separate
// notification channel. Push notifications can be layered on top later
// without changing this storage.

#define MAX_WATCH_PINS  16
#define EVENT_RING_SIZE 32

struct GpioEvent {
    uint32_t timestamp_ms;
    int8_t   level;
    int8_t   pin;
};

struct WatchedPin {
    bool      valid;
    int       pin;
    GpioEdge  edge;
    GpioEvent ring[EVENT_RING_SIZE];
    uint8_t   ring_head;     // next write slot
    uint8_t   ring_count;    // 0..EVENT_RING_SIZE
};

static WatchedPin       s_watched[MAX_WATCH_PINS];
static portMUX_TYPE     s_mux = portMUX_INITIALIZER_UNLOCKED;

static WatchedPin *find_watch(int pin)
{
    for (auto &w : s_watched) if (w.valid && w.pin == pin) return &w;
    return nullptr;
}

static WatchedPin *alloc_watch(int pin)
{
    for (auto &w : s_watched) {
        if (!w.valid) {
            w.valid = true;
            w.pin   = pin;
            w.ring_head = 0;
            w.ring_count = 0;
            return &w;
        }
    }
    return nullptr;
}

// Callback runs in the gpio worker task on Core 1 (see hal_gpio.cpp).
static void on_pin_event(int pin, void * /*arg*/)
{
    int level = hal_gpio_read(pin);
    portENTER_CRITICAL(&s_mux);
    WatchedPin *w = find_watch(pin);
    if (w) {
        GpioEvent ev = {
            .timestamp_ms = (uint32_t)((uint64_t)xTaskGetTickCount() * portTICK_PERIOD_MS),
            .level        = (int8_t)level,
            .pin          = (int8_t)pin,
        };
        w->ring[w->ring_head] = ev;
        w->ring_head = (w->ring_head + 1) % EVENT_RING_SIZE;
        if (w->ring_count < EVENT_RING_SIZE) w->ring_count++;
    }
    portEXIT_CRITICAL(&s_mux);
}

// ── tool: gpio_watch  (Tier 1 — new) ────────────────────────────────────────

static cJSON *t_gpio_watch(cJSON *a)
{
    cJSON *j_pin  = cJSON_GetObjectItem(a, "pin");
    cJSON *j_edge = cJSON_GetObjectItem(a, "edge");
    if (!j_pin) return nullptr;

    int         pin    = (int)j_pin->valuedouble;
    const char *edge_s = (j_edge && j_edge->valuestring) ? j_edge->valuestring : "BOTH";

    GpioEdge edge = GpioEdge::BOTH;
    if      (strcmp(edge_s, "RISING")  == 0) edge = GpioEdge::RISING;
    else if (strcmp(edge_s, "FALLING") == 0) edge = GpioEdge::FALLING;

    portENTER_CRITICAL(&s_mux);
    WatchedPin *w = find_watch(pin);
    if (!w) w = alloc_watch(pin);
    if (w) w->edge = edge;
    portEXIT_CRITICAL(&s_mux);

    if (!w) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "success", false);
        cJSON_AddStringToObject(r, "error", "too many watched pins");
        return r;
    }

    esp_err_t ret = hal_gpio_set_interrupt(pin, edge, on_pin_event, nullptr);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "pin",  pin);
    cJSON_AddStringToObject(r, "edge", edge_s);
    return r;
}

// ── tool: gpio_events  (Tier 1 — new) ───────────────────────────────────────
// Drain queued events for one pin (or all watched pins if pin is omitted).

static cJSON *t_gpio_events(cJSON *a)
{
    cJSON *j_pin = cJSON_GetObjectItem(a, "pin");
    int   want   = j_pin ? (int)j_pin->valuedouble : -1;

    cJSON *arr   = cJSON_CreateArray();
    int    total = 0;

    portENTER_CRITICAL(&s_mux);
    for (auto &w : s_watched) {
        if (!w.valid) continue;
        if (want >= 0 && w.pin != want) continue;
        // Drain in chronological order (oldest first).
        int start = (w.ring_head + EVENT_RING_SIZE - w.ring_count) % EVENT_RING_SIZE;
        for (uint8_t i = 0; i < w.ring_count; i++) {
            GpioEvent e = w.ring[(start + i) % EVENT_RING_SIZE];
            cJSON *o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "pin",          e.pin);
            cJSON_AddNumberToObject(o, "level",        e.level);
            cJSON_AddNumberToObject(o, "timestamp_ms", e.timestamp_ms);
            cJSON_AddItemToArray(arr, o);
            total++;
        }
        w.ring_count = 0;
    }
    portEXIT_CRITICAL(&s_mux);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddItemToObject(r,   "events", arr);
    cJSON_AddNumberToObject(r, "count",  total);
    return r;
}

// ── tool: gpio_unwatch  (Tier 1 — new) ──────────────────────────────────────

static cJSON *t_gpio_unwatch(cJSON *a)
{
    cJSON *j_pin = cJSON_GetObjectItem(a, "pin");
    if (!j_pin) return nullptr;
    int pin = (int)j_pin->valuedouble;

    portENTER_CRITICAL(&s_mux);
    WatchedPin *w = find_watch(pin);
    if (w) w->valid = false;
    portEXIT_CRITICAL(&s_mux);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", w != nullptr);
    cJSON_AddNumberToObject(r, "pin",     pin);
    return r;
}

// ── Tool table + driver registration ────────────────────────────────────────

static const Tool gpio_tools[] = {
    {"gpio_configure", t_gpio_configure, "Configure GPIO pin mode and pull resistor"},
    {"gpio_write",     t_gpio_write,     "Set a GPIO pin high (1) or low (0)"},
    {"gpio_read",      t_gpio_read,      "Read a GPIO pin level"},
    {"gpio_watch",     t_gpio_watch,     "Watch a GPIO pin for edges (RISING/FALLING/BOTH)"},
    {"gpio_events",    t_gpio_events,    "Drain queued events for watched pin(s)"},
    {"gpio_unwatch",   t_gpio_unwatch,   "Stop watching a GPIO pin"},
};

extern const Driver gpio_driver = {
    .name       = "gpio",
    .version    = "1.1.0",
    .init       = nullptr,
    .tools      = gpio_tools,
    .tool_count = sizeof(gpio_tools) / sizeof(gpio_tools[0]),
};
