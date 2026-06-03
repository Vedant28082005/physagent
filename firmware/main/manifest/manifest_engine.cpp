#include "manifest_engine.h"
#include "hal_gpio.h"
#include "hal_pwm.h"
#include "hal_adc.h"
#include "hal_i2c.h"
#include "task_runtime.h"
#include "driver_registry.h"
#include "cJSON.h"
#include "esp_chip_info.h"
#include "esp_idf_version.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_log.h"

static const char *TAG = "manifest";

// ── String converters ─────────────────────────────────────────────────────────

static const char *gpio_mode_str(GpioMode m)
{
    switch (m) {
        case GpioMode::INPUT:        return "INPUT";
        case GpioMode::OUTPUT:       return "OUTPUT";
        case GpioMode::INPUT_OUTPUT: return "INPUT_OUTPUT";
        default:                     return "UNKNOWN";
    }
}

static const char *gpio_pull_str(GpioPull p)
{
    switch (p) {
        case GpioPull::UP:   return "UP";
        case GpioPull::DOWN: return "DOWN";
        default:             return "NONE";
    }
}

static const char *adc_atten_str(AdcAtten a)
{
    switch (a) {
        case AdcAtten::ATT_0DB:  return "0dB (0-1.1V)";
        case AdcAtten::ATT_6DB:  return "6dB (0-2.2V)";
        case AdcAtten::ATT_11DB: return "11dB (0-3.9V)";
        default:                 return "unknown";
    }
}

// ── Build ─────────────────────────────────────────────────────────────────────

cJSON *manifest_engine_build(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return nullptr;

    // ── device ───────────────────────────────────────────────────────────────
    esp_chip_info_t chip;
    esp_chip_info(&chip);

    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char dev_id[24];
    snprintf(dev_id, sizeof(dev_id), "physagent-%02x%02x%02x", mac[3], mac[4], mac[5]);

    cJSON *device = cJSON_CreateObject();
    cJSON_AddStringToObject(device, "id",               dev_id);
    cJSON_AddStringToObject(device, "firmware_version", "0.1.0");
    cJSON_AddStringToObject(device, "idf_version",      IDF_VER);
    cJSON_AddStringToObject(device, "chip",             "ESP32");
    cJSON_AddNumberToObject(device, "cores",            chip.cores);
    cJSON_AddNumberToObject(device, "free_heap_bytes",  (double)esp_get_free_heap_size());
    cJSON_AddNumberToObject(device, "uptime_ms",        (double)(esp_timer_get_time() / 1000));
    cJSON_AddItemToObject(root, "device", device);

    // WiFi info
    wifi_ap_record_t ap = {};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        cJSON_AddStringToObject(device, "wifi_ssid", (char *)ap.ssid);
        cJSON_AddNumberToObject(device, "wifi_rssi", ap.rssi);
    } else {
        cJSON_AddStringToObject(device, "wifi_ssid", "disconnected");
    }

    // ── configured_gpio ──────────────────────────────────────────────────────
    cJSON *gpio_arr = cJSON_CreateArray();
    for (int i = 0; i < HAL_GPIO_MAX_PINS; i++) {
        const GpioPinState *s = hal_gpio_get_state(i);
        if (!s) continue;
        cJSON *pin = cJSON_CreateObject();
        cJSON_AddNumberToObject(pin, "pin",  i);
        cJSON_AddStringToObject(pin, "mode", gpio_mode_str(s->mode));
        cJSON_AddStringToObject(pin, "pull", gpio_pull_str(s->pull));
        if (s->current_level >= 0)
            cJSON_AddNumberToObject(pin, "level", s->current_level);
        cJSON_AddItemToArray(gpio_arr, pin);
    }
    cJSON_AddItemToObject(root, "configured_gpio", gpio_arr);

    // ── configured_pwm ───────────────────────────────────────────────────────
    cJSON *pwm_arr = cJSON_CreateArray();
    for (int i = 0; i < HAL_PWM_MAX_CHANNELS; i++) {
        const PwmChannelState *s = hal_pwm_get_state(i);
        if (!s) continue;
        cJSON *ch = cJSON_CreateObject();
        cJSON_AddNumberToObject(ch, "channel",           i);
        cJSON_AddNumberToObject(ch, "pin",               s->pin);
        cJSON_AddNumberToObject(ch, "freq_hz",           s->freq_hz);
        cJSON_AddNumberToObject(ch, "resolution_bits",   s->resolution_bits);
        cJSON_AddNumberToObject(ch, "duty_percent",      s->current_duty_percent);
        cJSON_AddItemToArray(pwm_arr, ch);
    }
    cJSON_AddItemToObject(root, "configured_pwm", pwm_arr);

    // ── configured_adc ───────────────────────────────────────────────────────
    cJSON *adc_arr = cJSON_CreateArray();
    for (int i = 0; i < HAL_ADC_CHANNEL_MAX; i++) {
        const AdcChannelState *s = hal_adc_get_state(i);
        if (!s) continue;
        cJSON *ch = cJSON_CreateObject();
        cJSON_AddNumberToObject(ch, "channel",      i);
        cJSON_AddStringToObject(ch, "attenuation",  adc_atten_str(s->attenuation));
        cJSON_AddBoolToObject(ch,   "calibrated",   s->cali_valid);
        cJSON_AddItemToArray(adc_arr, ch);
    }
    cJSON_AddItemToObject(root, "configured_adc", adc_arr);

    // ── i2c_devices ──────────────────────────────────────────────────────────
    cJSON *i2c_arr = cJSON_CreateArray();
    const I2cState *i2c = hal_i2c_get_state();
    if (i2c->initialized) {
        cJSON *bus = cJSON_CreateObject();
        cJSON_AddNumberToObject(bus, "sda_pin", i2c->sda_pin);
        cJSON_AddNumberToObject(bus, "scl_pin", i2c->scl_pin);
        cJSON_AddNumberToObject(bus, "freq_hz", i2c->freq_hz);
        cJSON *found = cJSON_CreateArray();
        for (int i = 0; i < i2c->found_count; i++) {
            char hex[7];
            snprintf(hex, sizeof(hex), "0x%02X", i2c->found_addrs[i]);
            cJSON_AddItemToArray(found, cJSON_CreateString(hex));
        }
        cJSON_AddItemToObject(bus, "devices", found);
        cJSON_AddItemToArray(i2c_arr, bus);
    }
    cJSON_AddItemToObject(root, "i2c", i2c_arr);

    // ── running_tasks ────────────────────────────────────────────────────────
    TaskInfo tasks[8] = {};
    int task_count = task_runtime_get_list(tasks, 8);
    cJSON *task_arr = cJSON_CreateArray();
    for (int i = 0; i < task_count; i++) {
        cJSON *t = cJSON_CreateObject();
        cJSON_AddStringToObject(t, "task_id",     tasks[i].task_id);
        cJSON_AddStringToObject(t, "description", tasks[i].description);
        cJSON_AddStringToObject(t, "status",      tasks[i].status);
        cJSON_AddNumberToObject(t, "uptime_ms",   tasks[i].uptime_ms);
        cJSON_AddItemToArray(task_arr, t);
    }
    cJSON_AddItemToObject(root, "running_tasks", task_arr);

    // ── capabilities ─────────────────────────────────────────────────────────
    cJSON *caps = cJSON_CreateObject();
    cJSON *gpio_pins = cJSON_CreateArray();
    int usable[] = {0,1,2,4,5,12,13,14,15,16,17,18,19,21,22,23,25,26,27,32,33,34,35,36,39};
    for (int p : usable) cJSON_AddItemToArray(gpio_pins, cJSON_CreateNumber(p));
    cJSON_AddItemToObject(caps, "gpio_pins",    gpio_pins);
    cJSON_AddNumberToObject(caps, "pwm_channels",  HAL_PWM_MAX_CHANNELS);
    cJSON_AddNumberToObject(caps, "adc_channels",  HAL_ADC_CHANNEL_MAX);
    cJSON_AddItemToObject(root, "capabilities", caps);

    // ── drivers (Tier 4 — registry self-introspection) ───────────────────────
    cJSON *drivers = cJSON_CreateArray();
    for (size_t i = 0; i < driver_registry_driver_count(); i++) {
        const Driver *d = driver_registry_driver_at(i);
        cJSON *d_obj = cJSON_CreateObject();
        cJSON_AddStringToObject(d_obj, "name",       d->name);
        cJSON_AddStringToObject(d_obj, "version",    d->version);
        cJSON_AddNumberToObject(d_obj, "tool_count", (double)d->tool_count);
        cJSON_AddItemToArray(drivers, d_obj);
    }
    cJSON_AddItemToObject(root, "drivers", drivers);

    // ── tools (sourced from the driver registry — no hand-written list) ─────
    cJSON *tools = cJSON_CreateArray();
    for (size_t i = 0; i < driver_registry_tool_count(); i++) {
        const Driver *owner = nullptr;
        const Tool *t = driver_registry_tool_at_with_owner(i, &owner);
        if (!t) continue;
        cJSON *t_obj = cJSON_CreateObject();
        cJSON_AddStringToObject(t_obj, "name",        t->name);
        cJSON_AddStringToObject(t_obj, "description", t->description ? t->description : "");
        if (owner) cJSON_AddStringToObject(t_obj, "driver", owner->name);
        cJSON_AddItemToArray(tools, t_obj);
    }
    cJSON_AddItemToObject(root, "tools", tools);

    ESP_LOGI(TAG, "manifest built: %d gpio, %d pwm, %d adc, %d tasks",
             cJSON_GetArraySize(gpio_arr), cJSON_GetArraySize(pwm_arr),
             cJSON_GetArraySize(adc_arr), task_count);
    return root;
}
