#pragma once
#include <cstdint>
#include "esp_err.h"

// Uses LEDC peripheral. Up to 8 channels (LEDC_CHANNEL_0..7).
// Recommended motor config: freq=20000, resolution_bits=10.

#define HAL_PWM_MAX_CHANNELS 8

// ── State tracking ────────────────────────────────────────────────────────────

struct PwmChannelState {
    bool     configured;
    int      pin;
    uint32_t freq_hz;
    int      resolution_bits;
    float    current_duty_percent;
};

// Returns read-only state for a configured channel, nullptr if not configured.
const PwmChannelState *hal_pwm_get_state(int channel);

// ── Control API ───────────────────────────────────────────────────────────────
esp_err_t hal_pwm_configure(int channel, int pin,
                              uint32_t freq_hz, int resolution_bits);
esp_err_t hal_pwm_set_duty(int channel, float duty_percent);
esp_err_t hal_pwm_stop(int channel);
