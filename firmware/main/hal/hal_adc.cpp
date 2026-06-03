#include "hal_adc.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"
#include <cstring>

static const char *TAG = "hal_adc";

// ── State registry ────────────────────────────────────────────────────────────

static AdcChannelState           s_channels[HAL_ADC_CHANNEL_MAX] = {};
static adc_oneshot_unit_handle_t s_adc_handle = nullptr;

const AdcChannelState *hal_adc_get_state(int channel)
{
    if (channel < 0 || channel >= HAL_ADC_CHANNEL_MAX) return nullptr;
    if (!s_channels[channel].configured)               return nullptr;
    return &s_channels[channel];
}

// ── Internal helpers ──────────────────────────────────────────────────────────

static void ensure_adc_unit()
{
    if (s_adc_handle) return;
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id  = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &s_adc_handle));
}

// ── Public API ────────────────────────────────────────────────────────────────

esp_err_t hal_adc_configure(int channel, AdcAtten atten)
{
    if (channel < 0 || channel >= HAL_ADC_CHANNEL_MAX) return ESP_ERR_INVALID_ARG;

    ensure_adc_unit();

    adc_atten_t esp_atten;
    switch (atten) {
        case AdcAtten::ATT_0DB:  esp_atten = ADC_ATTEN_DB_0;  break;
        case AdcAtten::ATT_6DB:  esp_atten = ADC_ATTEN_DB_6;  break;
        case AdcAtten::ATT_11DB:
        default:                 esp_atten = ADC_ATTEN_DB_12; break;
    }

    adc_oneshot_chan_cfg_t ch_cfg = {
        .atten    = esp_atten,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    esp_err_t ret = adc_oneshot_config_channel(s_adc_handle,
                                                (adc_channel_t)channel, &ch_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_config_channel %d failed: %d", channel, ret);
        return ret;
    }

    adc_cali_handle_t cali = nullptr;
    bool cali_ok = false;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id  = ADC_UNIT_1,
        .chan     = (adc_channel_t)channel,
        .atten    = esp_atten,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &cali) == ESP_OK) cali_ok = true;
#endif

#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    if (!cali_ok) {
        adc_cali_line_fitting_config_t lf_cfg = {
            .unit_id  = ADC_UNIT_1,
            .atten    = esp_atten,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        if (adc_cali_create_scheme_line_fitting(&lf_cfg, &cali) == ESP_OK) cali_ok = true;
    }
#endif

    if (!cali_ok) ESP_LOGW(TAG, "ADC ch%d: no calibration", channel);

    // Free old cali handle if reconfiguring
    if (s_channels[channel].cali_valid && s_channels[channel].cali_handle) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_delete_scheme_curve_fitting(s_channels[channel].cali_handle);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
        adc_cali_delete_scheme_line_fitting(s_channels[channel].cali_handle);
#endif
    }

    s_channels[channel] = { true, atten, cali, cali_ok };
    ESP_LOGI(TAG, "ADC ch%d configured, calibration %s", channel, cali_ok ? "OK" : "NONE");
    return ESP_OK;
}

int hal_adc_read_raw(int channel)
{
    if (channel < 0 || channel >= HAL_ADC_CHANNEL_MAX) return -1;
    if (!s_channels[channel].configured)               return -1;
    int raw = 0;
    if (adc_oneshot_read(s_adc_handle, (adc_channel_t)channel, &raw) != ESP_OK) return -1;
    return raw;
}

int hal_adc_read_mv(int channel)
{
    if (channel < 0 || channel >= HAL_ADC_CHANNEL_MAX) return -1;
    if (!s_channels[channel].configured)               return -1;
    int raw = 0;
    if (adc_oneshot_read(s_adc_handle, (adc_channel_t)channel, &raw) != ESP_OK) return -1;

    if (s_channels[channel].cali_valid && s_channels[channel].cali_handle) {
        int mv = 0;
        if (adc_cali_raw_to_voltage(s_channels[channel].cali_handle, raw, &mv) == ESP_OK)
            return mv;
    }
    return (raw * 3900) / 4095;  // uncalibrated fallback
}
