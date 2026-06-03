#pragma once
#include <cstdint>
#include "esp_err.h"
#include "esp_adc/adc_cali.h"

// Attenuation controls input voltage range:
//   ATT_0DB  → 0–1.1 V
//   ATT_6DB  → 0–2.2 V
//   ATT_11DB → 0–3.9 V  (use for 3.3 V signals)
enum class AdcAtten { ATT_0DB, ATT_6DB, ATT_11DB };

#define HAL_ADC_CHANNEL_MAX 10  // ADC1: channels 0-9 on ESP32

// ── State tracking ────────────────────────────────────────────────────────────

struct AdcChannelState {
    bool              configured;
    AdcAtten          attenuation;
    adc_cali_handle_t cali_handle;
    bool              cali_valid;
};

// Returns read-only state for a configured channel, nullptr if not configured.
const AdcChannelState *hal_adc_get_state(int channel);

// ── Control API ───────────────────────────────────────────────────────────────
esp_err_t hal_adc_configure(int channel, AdcAtten atten);
int       hal_adc_read_mv(int channel);   // calibrated millivolts
int       hal_adc_read_raw(int channel);  // raw 12-bit count
