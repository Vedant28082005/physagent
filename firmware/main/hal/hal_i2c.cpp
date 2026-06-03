#include "hal_i2c.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include <cstring>

static const char *TAG = "hal_i2c";

// ── State ─────────────────────────────────────────────────────────────────────

static I2cState              s_state     = {};
static i2c_master_bus_handle_t s_bus     = nullptr;

// Per-address device handle cache — avoids re-adding on every call.
struct DevHandle {
    uint8_t                 address;
    i2c_master_dev_handle_t handle;
};
static DevHandle s_dev_cache[HAL_I2C_MAX_DEVICES] = {};
static int       s_dev_count = 0;

const I2cState *hal_i2c_get_state(void)
{
    return &s_state;
}

// ── Internal helpers ──────────────────────────────────────────────────────────

static i2c_master_dev_handle_t get_dev_handle(uint8_t address)
{
    // Check cache first
    for (int i = 0; i < s_dev_count; i++) {
        if (s_dev_cache[i].address == address) return s_dev_cache[i].handle;
    }

    // Not cached — add to bus
    if (s_dev_count >= HAL_I2C_MAX_DEVICES) {
        ESP_LOGE(TAG, "Device handle cache full");
        return nullptr;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length  = I2C_ADDR_BIT_LEN_7,
        .device_address   = address,
        .scl_speed_hz     = s_state.freq_hz,
    };
    i2c_master_dev_handle_t handle;
    if (i2c_master_bus_add_device(s_bus, &dev_cfg, &handle) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add device 0x%02X", address);
        return nullptr;
    }

    s_dev_cache[s_dev_count++] = { address, handle };
    ESP_LOGD(TAG, "Added device 0x%02X to bus", address);
    return handle;
}

// ── Public API ────────────────────────────────────────────────────────────────

esp_err_t hal_i2c_init(int sda_pin, int scl_pin, uint32_t freq_hz)
{
    // Delete existing bus if reinitialising
    if (s_bus) {
        // Remove all cached device handles
        for (int i = 0; i < s_dev_count; i++) {
            i2c_master_bus_rm_device(s_dev_cache[i].handle);
        }
        s_dev_count = 0;
        i2c_del_master_bus(s_bus);
        s_bus = nullptr;
    }

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port            = I2C_NUM_0,
        .sda_io_num          = (gpio_num_t)sda_pin,
        .scl_io_num          = (gpio_num_t)scl_pin,
        .clk_source          = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt   = 7,
        .intr_priority       = 0,
        .trans_queue_depth   = 0,
        .flags = {
            .enable_internal_pullup = true,
        },
    };

    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2c_new_master_bus failed: %d", ret);
        return ret;
    }

    s_state.initialized = true;
    s_state.sda_pin     = sda_pin;
    s_state.scl_pin     = scl_pin;
    s_state.freq_hz     = freq_hz;
    s_state.found_count = 0;

    ESP_LOGI(TAG, "I2C init: SDA=%d SCL=%d freq=%luHz", sda_pin, scl_pin, freq_hz);
    return ESP_OK;
}

int hal_i2c_scan(void)
{
    if (!s_bus) {
        ESP_LOGE(TAG, "I2C not initialised");
        return 0;
    }

    s_state.found_count = 0;
    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        esp_err_t ret = i2c_master_probe(s_bus, addr, 10);
        if (ret == ESP_OK) {
            if (s_state.found_count < HAL_I2C_MAX_SCAN) {
                s_state.found_addrs[s_state.found_count++] = addr;
            }
            ESP_LOGI(TAG, "Found device at 0x%02X", addr);
        }
    }

    ESP_LOGI(TAG, "Scan complete: %d device(s)", s_state.found_count);
    return s_state.found_count;
}

esp_err_t hal_i2c_write_reg(uint8_t address, uint8_t reg,
                              const uint8_t *data, size_t len)
{
    i2c_master_dev_handle_t dev = get_dev_handle(address);
    if (!dev) return ESP_ERR_NOT_FOUND;

    // Build [reg, data...] buffer
    uint8_t buf[len + 1];
    buf[0] = reg;
    memcpy(buf + 1, data, len);

    esp_err_t ret = i2c_master_transmit(dev, buf, len + 1, 100);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "write_reg 0x%02X reg=0x%02X failed: %d", address, reg, ret);
    }
    return ret;
}

esp_err_t hal_i2c_read_reg(uint8_t address, uint8_t reg,
                             uint8_t *buf, size_t len)
{
    i2c_master_dev_handle_t dev = get_dev_handle(address);
    if (!dev) return ESP_ERR_NOT_FOUND;

    esp_err_t ret = i2c_master_transmit_receive(dev, &reg, 1, buf, len, 100);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "read_reg 0x%02X reg=0x%02X failed: %d", address, reg, ret);
    }
    return ret;
}

esp_err_t hal_i2c_write_raw(uint8_t address, const uint8_t *data, size_t len)
{
    i2c_master_dev_handle_t dev = get_dev_handle(address);
    if (!dev) return ESP_ERR_NOT_FOUND;

    esp_err_t ret = i2c_master_transmit(dev, data, len, 100);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "write_raw 0x%02X failed: %d", address, ret);
    }
    return ret;
}

esp_err_t hal_i2c_read_raw(uint8_t address, uint8_t *buf, size_t len)
{
    i2c_master_dev_handle_t dev = get_dev_handle(address);
    if (!dev) return ESP_ERR_NOT_FOUND;

    esp_err_t ret = i2c_master_receive(dev, buf, len, 100);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "read_raw 0x%02X failed: %d", address, ret);
    }
    return ret;
}
