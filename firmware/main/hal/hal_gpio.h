#pragma once
#include <cstdint>
#include "esp_err.h"

enum class GpioMode { INPUT, OUTPUT, INPUT_OUTPUT };
enum class GpioPull { NONE, UP, DOWN };
enum class GpioEdge { RISING, FALLING, BOTH };

using GpioIsrCallback = void (*)(int pin, void *arg);

// ── State tracking ────────────────────────────────────────────────────────────
#define HAL_GPIO_MAX_PINS 40

struct GpioPinState {
    bool     configured;
    GpioMode mode;
    GpioPull pull;
    int      current_level;  // last written level; -1 for inputs
};

// Returns read-only state for a configured pin, nullptr if not configured.
const GpioPinState *hal_gpio_get_state(int pin);

// ── Control API ───────────────────────────────────────────────────────────────
esp_err_t hal_gpio_configure(int pin, GpioMode mode, GpioPull pull);
esp_err_t hal_gpio_write(int pin, int level);
int       hal_gpio_read(int pin);
esp_err_t hal_gpio_set_interrupt(int pin, GpioEdge edge,
                                  GpioIsrCallback cb, void *arg);
