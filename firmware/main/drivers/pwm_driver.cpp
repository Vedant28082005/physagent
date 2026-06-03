#include "driver_registry.h"
#include "hal_pwm.h"

static cJSON *t_pwm_configure(cJSON *a)
{
    cJSON *j_ch   = cJSON_GetObjectItem(a, "channel");
    cJSON *j_pin  = cJSON_GetObjectItem(a, "pin");
    cJSON *j_freq = cJSON_GetObjectItem(a, "freq_hz");
    cJSON *j_res  = cJSON_GetObjectItem(a, "resolution_bits");
    if (!j_ch || !j_pin) return nullptr;

    int      ch   = (int)j_ch->valuedouble;
    int      pin  = (int)j_pin->valuedouble;
    uint32_t freq = j_freq ? (uint32_t)j_freq->valuedouble : 20000;
    int      res  = j_res  ? (int)j_res->valuedouble       : 10;

    esp_err_t ret = hal_pwm_configure(ch, pin, freq, res);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success",          ret == ESP_OK);
    cJSON_AddNumberToObject(r, "channel",          ch);
    cJSON_AddNumberToObject(r, "pin",              pin);
    cJSON_AddNumberToObject(r, "freq_hz",          freq);
    cJSON_AddNumberToObject(r, "resolution_bits",  res);
    return r;
}

static cJSON *t_pwm_set_duty(cJSON *a)
{
    cJSON *j_ch   = cJSON_GetObjectItem(a, "channel");
    cJSON *j_duty = cJSON_GetObjectItem(a, "duty_percent");
    if (!j_ch || !j_duty) return nullptr;

    int   ch   = (int)j_ch->valuedouble;
    float duty = (float)j_duty->valuedouble;

    esp_err_t ret = hal_pwm_set_duty(ch, duty);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success",      ret == ESP_OK);
    cJSON_AddNumberToObject(r, "channel",      ch);
    cJSON_AddNumberToObject(r, "duty_percent", duty);
    return r;
}

static cJSON *t_pwm_stop(cJSON *a)
{
    cJSON *j_ch = cJSON_GetObjectItem(a, "channel");
    if (!j_ch) return nullptr;

    int ch = (int)j_ch->valuedouble;
    esp_err_t ret = hal_pwm_stop(ch);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "channel", ch);
    return r;
}

static const Tool pwm_tools[] = {
    {"pwm_configure", t_pwm_configure, "Configure LEDC PWM channel on a pin"},
    {"pwm_set_duty",  t_pwm_set_duty,  "Set PWM duty cycle 0.0-100.0%"},
    {"pwm_stop",      t_pwm_stop,      "Stop a PWM channel and set output low"},
};

extern const Driver pwm_driver = {
    .name       = "pwm",
    .version    = "1.0.0",
    .init       = nullptr,
    .tools      = pwm_tools,
    .tool_count = sizeof(pwm_tools) / sizeof(pwm_tools[0]),
};
