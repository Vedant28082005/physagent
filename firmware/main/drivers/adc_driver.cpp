#include "driver_registry.h"
#include "hal_adc.h"
#include <cstring>

static cJSON *t_adc_read(cJSON *a)
{
    cJSON *j_ch  = cJSON_GetObjectItem(a, "channel");
    cJSON *j_att = cJSON_GetObjectItem(a, "attenuation");
    if (!j_ch) return nullptr;

    int         ch    = (int)j_ch->valuedouble;
    const char *att_s = (j_att && j_att->valuestring) ? j_att->valuestring : "11db";

    AdcAtten atten = AdcAtten::ATT_11DB;
    if      (strcmp(att_s, "0db") == 0) atten = AdcAtten::ATT_0DB;
    else if (strcmp(att_s, "6db") == 0) atten = AdcAtten::ATT_6DB;

    hal_adc_configure(ch, atten);
    int mv  = hal_adc_read_mv(ch);
    int raw = hal_adc_read_raw(ch);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "channel",     ch);
    cJSON_AddNumberToObject(r, "millivolts",  mv);
    cJSON_AddNumberToObject(r, "raw",         raw);
    cJSON_AddStringToObject(r, "attenuation", att_s);
    return r;
}

static const Tool adc_tools[] = {
    {"adc_read", t_adc_read, "Read ADC channel, returns millivolts + raw"},
};

extern const Driver adc_driver = {
    .name       = "adc",
    .version    = "1.0.0",
    .init       = nullptr,
    .tools      = adc_tools,
    .tool_count = sizeof(adc_tools) / sizeof(adc_tools[0]),
};
