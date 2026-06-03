#include "hal_pwm.h"
#include "driver/ledc.h"
#include "esp_log.h"

static const char *TAG = "hal_pwm";

// ── State registry ────────────────────────────────────────────────────────────

static PwmChannelState s_channels[HAL_PWM_MAX_CHANNELS] = {};

const PwmChannelState *hal_pwm_get_state(int channel)
{
    if (channel < 0 || channel >= HAL_PWM_MAX_CHANNELS) return nullptr;
    if (!s_channels[channel].configured)                return nullptr;
    return &s_channels[channel];
}

// ── Public API ────────────────────────────────────────────────────────────────

esp_err_t hal_pwm_configure(int channel, int pin,
                              uint32_t freq_hz, int resolution_bits)
{
    if (channel < 0 || channel >= HAL_PWM_MAX_CHANNELS) return ESP_ERR_INVALID_ARG;

    ledc_timer_config_t timer = {
        .speed_mode      = LEDC_LOW_SPEED_MODE,
        .duty_resolution = (ledc_timer_bit_t)resolution_bits,
        .timer_num       = (ledc_timer_t)(channel / 2),
        .freq_hz         = freq_hz,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    esp_err_t ret = ledc_timer_config(&timer);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "ledc_timer_config ch%d failed: %d", channel, ret); return ret; }

    ledc_channel_config_t ch = {
        .gpio_num   = pin,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = (ledc_channel_t)channel,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = (ledc_timer_t)(channel / 2),
        .duty       = 0,
        .hpoint     = 0,
    };
    ret = ledc_channel_config(&ch);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "ledc_channel_config ch%d failed: %d", channel, ret); return ret; }

    s_channels[channel] = { true, pin, freq_hz, resolution_bits, 0.0f };
    ESP_LOGI(TAG, "PWM ch%d pin%d freq=%luHz res=%dbit", channel, pin, freq_hz, resolution_bits);
    return ESP_OK;
}

esp_err_t hal_pwm_set_duty(int channel, float duty_percent)
{
    if (channel < 0 || channel >= HAL_PWM_MAX_CHANNELS) return ESP_ERR_INVALID_ARG;
    if (!s_channels[channel].configured)                return ESP_ERR_INVALID_STATE;

    if (duty_percent < 0.0f)   duty_percent = 0.0f;
    if (duty_percent > 100.0f) duty_percent = 100.0f;

    uint32_t max_duty = (1u << s_channels[channel].resolution_bits) - 1;
    uint32_t duty     = (uint32_t)(duty_percent / 100.0f * max_duty);

    esp_err_t ret = ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)channel, duty);
    if (ret != ESP_OK) return ret;
    ret = ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)channel);
    if (ret == ESP_OK) s_channels[channel].current_duty_percent = duty_percent;
    return ret;
}

esp_err_t hal_pwm_stop(int channel)
{
    if (channel < 0 || channel >= HAL_PWM_MAX_CHANNELS) return ESP_ERR_INVALID_ARG;
    esp_err_t ret = ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)channel, 0);
    if (ret != ESP_OK) return ret;
    ret = ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)channel);
    if (ret != ESP_OK) return ret;
    ret = ledc_stop(LEDC_LOW_SPEED_MODE, (ledc_channel_t)channel, 0);
    if (ret == ESP_OK && s_channels[channel].configured) {
        s_channels[channel].current_duty_percent = 0.0f;
    }
    return ret;
}
