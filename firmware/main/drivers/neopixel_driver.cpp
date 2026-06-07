// NeoPixel / WS2812B driver — Sprint 2 of Tier 1
//
// Uses the official espressif/led_strip managed component which speaks WS2812,
// WS2812B and SK6812 timing over the RMT peripheral. We expose a tiny tool
// surface that AI agents can drive without knowing anything about RMT,
// encoders, or strip timing.
//
// Tools:
//   neopixel_configure(pin, count, [model])
//   neopixel_set_pixel(index, r, g, b)
//   neopixel_fill(r, g, b)
//   neopixel_clear()
//   neopixel_brightness(percent)
//
// Every tool that mutates pixels also refreshes the strip — agents don't have
// to remember a separate "show" step. Brightness scaling is applied inside
// this driver before bytes hit the led_strip API.

#include "driver_registry.h"
#include "led_strip.h"
#include "esp_log.h"
#include <cstring>

static const char *TAG = "neopixel";

// ── State ────────────────────────────────────────────────────────────────────

#define NEOPIXEL_MAX_LEDS 256

static led_strip_handle_t s_strip       = nullptr;
static int                s_pin         = -1;
static int                s_count       = 0;
static int                s_brightness  = 100;          // 0..100 percent
static uint8_t            s_buffer[NEOPIXEL_MAX_LEDS][3]; // raw RGB per pixel

// ── Internal helpers ─────────────────────────────────────────────────────────

static inline uint8_t apply_brightness(uint8_t v)
{
    return (uint8_t)((int)v * s_brightness / 100);
}

static esp_err_t refresh(void)
{
    if (!s_strip) return ESP_ERR_INVALID_STATE;
    for (int i = 0; i < s_count; i++) {
        led_strip_set_pixel(s_strip, i,
            apply_brightness(s_buffer[i][0]),
            apply_brightness(s_buffer[i][1]),
            apply_brightness(s_buffer[i][2]));
    }
    return led_strip_refresh(s_strip);
}

// ── tool: neopixel_configure ─────────────────────────────────────────────────

static cJSON *t_neopixel_configure(cJSON *a)
{
    cJSON *j_pin   = cJSON_GetObjectItem(a, "pin");
    cJSON *j_count = cJSON_GetObjectItem(a, "count");
    cJSON *j_model = cJSON_GetObjectItem(a, "model");
    if (!j_pin || !j_count) return nullptr;

    int         pin   = (int)j_pin->valuedouble;
    int         count = (int)j_count->valuedouble;
    const char *model = (j_model && j_model->valuestring) ? j_model->valuestring : "ws2812";

    if (count <= 0 || count > NEOPIXEL_MAX_LEDS) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "success", false);
        cJSON_AddStringToObject(r, "error", "count must be 1..256");
        return r;
    }

    // Re-init if already configured
    if (s_strip) {
        led_strip_clear(s_strip);
        led_strip_del(s_strip);
        s_strip = nullptr;
    }

    led_strip_config_t strip_cfg = {
        .strip_gpio_num     = pin,
        .max_leds           = (uint32_t)count,
        .led_model          = LED_MODEL_WS2812,    // default
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags              = { .invert_out = false },
    };
    if (strcmp(model, "sk6812") == 0) strip_cfg.led_model = LED_MODEL_SK6812;

    led_strip_rmt_config_t rmt_cfg = {
        .clk_src           = RMT_CLK_SRC_DEFAULT,
        .resolution_hz     = 10 * 1000 * 1000,     // 10 MHz — required by WS2812 timing
        .mem_block_symbols = 64,
        .flags             = { .with_dma = false },
    };

    esp_err_t ret = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "led_strip_new_rmt_device failed: %d", ret);
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "success", false);
        cJSON_AddStringToObject(r, "error", "init failed (RMT busy?)");
        return r;
    }

    s_pin   = pin;
    s_count = count;
    memset(s_buffer, 0, sizeof(s_buffer));
    led_strip_clear(s_strip);

    ESP_LOGI(TAG, "configured pin=%d count=%d model=%s", pin, count, model);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", true);
    cJSON_AddNumberToObject(r, "pin",     pin);
    cJSON_AddNumberToObject(r, "count",   count);
    cJSON_AddStringToObject(r, "model",   model);
    cJSON_AddNumberToObject(r, "brightness", s_brightness);
    return r;
}

// ── tool: neopixel_set_pixel ─────────────────────────────────────────────────

static cJSON *t_neopixel_set_pixel(cJSON *a)
{
    if (!s_strip) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "success", false);
        cJSON_AddStringToObject(r, "error", "configure first");
        return r;
    }

    cJSON *j_i = cJSON_GetObjectItem(a, "index");
    cJSON *j_r = cJSON_GetObjectItem(a, "r");
    cJSON *j_g = cJSON_GetObjectItem(a, "g");
    cJSON *j_b = cJSON_GetObjectItem(a, "b");
    if (!j_i || !j_r || !j_g || !j_b) return nullptr;

    int i  = (int)j_i->valuedouble;
    if (i < 0 || i >= s_count) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "success", false);
        cJSON_AddStringToObject(r, "error", "index out of range");
        return r;
    }

    s_buffer[i][0] = (uint8_t)j_r->valuedouble;
    s_buffer[i][1] = (uint8_t)j_g->valuedouble;
    s_buffer[i][2] = (uint8_t)j_b->valuedouble;

    esp_err_t ret = refresh();

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "index",   i);
    return r;
}

// ── tool: neopixel_fill ──────────────────────────────────────────────────────

static cJSON *t_neopixel_fill(cJSON *a)
{
    if (!s_strip) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "success", false);
        cJSON_AddStringToObject(r, "error", "configure first");
        return r;
    }

    cJSON *j_r = cJSON_GetObjectItem(a, "r");
    cJSON *j_g = cJSON_GetObjectItem(a, "g");
    cJSON *j_b = cJSON_GetObjectItem(a, "b");
    if (!j_r || !j_g || !j_b) return nullptr;

    uint8_t r8 = (uint8_t)j_r->valuedouble;
    uint8_t g8 = (uint8_t)j_g->valuedouble;
    uint8_t b8 = (uint8_t)j_b->valuedouble;

    for (int i = 0; i < s_count; i++) {
        s_buffer[i][0] = r8;
        s_buffer[i][1] = g8;
        s_buffer[i][2] = b8;
    }
    esp_err_t ret = refresh();

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "count",   s_count);
    return r;
}

// ── tool: neopixel_clear ─────────────────────────────────────────────────────

static cJSON *t_neopixel_clear(cJSON * /*a*/)
{
    if (!s_strip) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "success", false);
        cJSON_AddStringToObject(r, "error", "configure first");
        return r;
    }
    memset(s_buffer, 0, sizeof(s_buffer));
    esp_err_t ret = led_strip_clear(s_strip);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success", ret == ESP_OK);
    return r;
}

// ── tool: neopixel_brightness ────────────────────────────────────────────────

static cJSON *t_neopixel_brightness(cJSON *a)
{
    cJSON *j = cJSON_GetObjectItem(a, "percent");
    if (!j) return nullptr;
    int pct = (int)j->valuedouble;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    s_brightness = pct;

    esp_err_t ret = ESP_OK;
    if (s_strip) ret = refresh();

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "percent", pct);
    return r;
}

// ── Tool table + driver registration ────────────────────────────────────────

static const Tool neopixel_tools[] = {
    {"neopixel_configure",  t_neopixel_configure,
        "Configure a WS2812/WS2812B/SK6812 strip on a GPIO pin"},
    {"neopixel_set_pixel",  t_neopixel_set_pixel,
        "Set a single pixel's RGB colour (auto-refreshes)"},
    {"neopixel_fill",       t_neopixel_fill,
        "Fill all pixels with the same RGB colour"},
    {"neopixel_clear",      t_neopixel_clear,
        "Turn every pixel off"},
    {"neopixel_brightness", t_neopixel_brightness,
        "Global brightness scaling 0..100%"},
};

extern const Driver neopixel_driver = {
    .name       = "neopixel",
    .version    = "1.0.0",
    .init       = nullptr,
    .tools      = neopixel_tools,
    .tool_count = sizeof(neopixel_tools) / sizeof(neopixel_tools[0]),
};
