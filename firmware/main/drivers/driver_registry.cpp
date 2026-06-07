#include "driver_registry.h"
#include "esp_log.h"
#include <cstring>

static const char *TAG = "drv_reg";

// ── Forward declarations of every driver (one per file in this folder) ──────
extern const Driver gpio_driver;
extern const Driver pwm_driver;
extern const Driver adc_driver;
extern const Driver i2c_driver;
extern const Driver neopixel_driver;
extern const Driver task_driver;
extern const Driver system_driver;

// Master list. Add a new driver = add its file + extern above + one entry here.
static const Driver *const ALL_DRIVERS[] = {
    &gpio_driver,
    &pwm_driver,
    &adc_driver,
    &i2c_driver,
    &neopixel_driver,
    &task_driver,
    &system_driver,
};
static constexpr size_t NUM_DRIVERS = sizeof(ALL_DRIVERS) / sizeof(ALL_DRIVERS[0]);

// ── Public API ────────────────────────────────────────────────────────────────

void driver_registry_init(void)
{
    size_t total_tools = 0;
    for (size_t i = 0; i < NUM_DRIVERS; i++) {
        const Driver *d = ALL_DRIVERS[i];
        total_tools += d->tool_count;
        if (d->init) {
            esp_err_t ret = d->init();
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "driver '%s' init returned %d", d->name, ret);
            }
        }
        ESP_LOGI(TAG, "registered '%s' v%s — %u tool(s)",
                 d->name, d->version, (unsigned)d->tool_count);
    }
    ESP_LOGI(TAG, "registry ready: %u driver(s), %u tool(s)",
             (unsigned)NUM_DRIVERS, (unsigned)total_tools);
}

cJSON *driver_registry_dispatch(const char *tool_name, cJSON *args)
{
    if (!tool_name) return nullptr;
    for (size_t i = 0; i < NUM_DRIVERS; i++) {
        const Driver *d = ALL_DRIVERS[i];
        for (size_t t = 0; t < d->tool_count; t++) {
            if (strcmp(d->tools[t].name, tool_name) == 0) {
                return d->tools[t].handler(args);
            }
        }
    }
    return nullptr;
}

size_t driver_registry_driver_count(void)
{
    return NUM_DRIVERS;
}

const Driver *driver_registry_driver_at(size_t index)
{
    return (index < NUM_DRIVERS) ? ALL_DRIVERS[index] : nullptr;
}

size_t driver_registry_tool_count(void)
{
    size_t n = 0;
    for (size_t i = 0; i < NUM_DRIVERS; i++) n += ALL_DRIVERS[i]->tool_count;
    return n;
}

const Tool *driver_registry_tool_at(size_t index)
{
    return driver_registry_tool_at_with_owner(index, nullptr);
}

const Tool *driver_registry_tool_at_with_owner(size_t index,
                                                 const Driver **owner_out)
{
    size_t cursor = 0;
    for (size_t i = 0; i < NUM_DRIVERS; i++) {
        const Driver *d = ALL_DRIVERS[i];
        if (index < cursor + d->tool_count) {
            if (owner_out) *owner_out = d;
            return &d->tools[index - cursor];
        }
        cursor += d->tool_count;
    }
    if (owner_out) *owner_out = nullptr;
    return nullptr;
}
