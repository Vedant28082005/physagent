#pragma once
#include <cstdint>
#include "esp_err.h"

#define HAL_I2C_MAX_DEVICES 16   // max cached device handles
#define HAL_I2C_MAX_SCAN    16   // max addresses returned by scan

// ── State tracking ────────────────────────────────────────────────────────────

struct I2cState {
    bool     initialized;
    int      sda_pin;
    int      scl_pin;
    uint32_t freq_hz;
    uint8_t  found_addrs[HAL_I2C_MAX_SCAN];
    int      found_count;
};

const I2cState *hal_i2c_get_state(void);

// ── Control API ───────────────────────────────────────────────────────────────

// Initialise the I2C master bus on the given pins.
// Call once before any read/write. Safe to call again to reinitialise.
esp_err_t hal_i2c_init(int sda_pin, int scl_pin, uint32_t freq_hz);

// Scan the bus. Fills found_addrs[] in the state and returns count.
int hal_i2c_scan(void);

// Write `len` bytes of `data` to register `reg` on device at `address`.
esp_err_t hal_i2c_write_reg(uint8_t address, uint8_t reg,
                              const uint8_t *data, size_t len);

// Read `len` bytes from register `reg` on device at `address` into `buf`.
esp_err_t hal_i2c_read_reg(uint8_t address, uint8_t reg,
                             uint8_t *buf, size_t len);

// Raw write (no register byte — for devices like AHT21 that use command sequences).
esp_err_t hal_i2c_write_raw(uint8_t address, const uint8_t *data, size_t len);

// Raw read (no register byte).
esp_err_t hal_i2c_read_raw(uint8_t address, uint8_t *buf, size_t len);
