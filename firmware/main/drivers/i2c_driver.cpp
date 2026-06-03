#include "driver_registry.h"
#include "hal_i2c.h"
#include <cstdio>
#include <cstring>

static cJSON *t_i2c_init(cJSON *a)
{
    cJSON *j_sda  = cJSON_GetObjectItem(a, "sda_pin");
    cJSON *j_scl  = cJSON_GetObjectItem(a, "scl_pin");
    cJSON *j_freq = cJSON_GetObjectItem(a, "freq_hz");
    if (!j_sda || !j_scl) return nullptr;

    int      sda  = (int)j_sda->valuedouble;
    int      scl  = (int)j_scl->valuedouble;
    uint32_t freq = j_freq ? (uint32_t)j_freq->valuedouble : 100000;

    esp_err_t ret = hal_i2c_init(sda, scl, freq);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success",  ret == ESP_OK);
    cJSON_AddNumberToObject(r, "sda_pin",  sda);
    cJSON_AddNumberToObject(r, "scl_pin",  scl);
    cJSON_AddNumberToObject(r, "freq_hz",  freq);
    return r;
}

static cJSON *t_i2c_scan(cJSON * /*a*/)
{
    int count = hal_i2c_scan();
    const I2cState *s = hal_i2c_get_state();

    cJSON *r    = cJSON_CreateObject();
    cJSON *devs = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        char hex[7];
        snprintf(hex, sizeof(hex), "0x%02X", s->found_addrs[i]);
        cJSON_AddItemToArray(devs, cJSON_CreateString(hex));
    }
    cJSON_AddItemToObject(r,   "devices", devs);
    cJSON_AddNumberToObject(r, "count",   count);
    return r;
}

static cJSON *t_i2c_write(cJSON *a)
{
    cJSON *j_addr = cJSON_GetObjectItem(a, "address");
    cJSON *j_data = cJSON_GetObjectItem(a, "data");
    if (!j_addr || !j_data || !cJSON_IsArray(j_data)) return nullptr;

    uint8_t addr = (uint8_t)j_addr->valuedouble;
    int     len  = cJSON_GetArraySize(j_data);
    if (len <= 0 || len > 64) return nullptr;

    uint8_t buf[64];
    for (int i = 0; i < len; i++) {
        buf[i] = (uint8_t)cJSON_GetArrayItem(j_data, i)->valuedouble;
    }

    esp_err_t ret = hal_i2c_write_raw(addr, buf, len);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "address", addr);
    return r;
}

static cJSON *t_i2c_read(cJSON *a)
{
    cJSON *j_addr = cJSON_GetObjectItem(a, "address");
    cJSON *j_len  = cJSON_GetObjectItem(a, "length");
    if (!j_addr || !j_len) return nullptr;

    uint8_t addr = (uint8_t)j_addr->valuedouble;
    int     len  = (int)j_len->valuedouble;
    if (len <= 0 || len > 64) return nullptr;

    uint8_t   buf[64] = {};
    esp_err_t ret     = hal_i2c_read_raw(addr, buf, len);

    cJSON *r    = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "address", addr);

    cJSON *bytes = cJSON_CreateArray();
    char   hex_str[len * 3 + 1];
    hex_str[0] = '\0';
    for (int i = 0; i < len; i++) {
        cJSON_AddItemToArray(bytes, cJSON_CreateNumber(buf[i]));
        char h[4];
        snprintf(h, sizeof(h), "%02X ", buf[i]);
        strncat(hex_str, h, sizeof(hex_str) - strlen(hex_str) - 1);
    }
    cJSON_AddItemToObject(r,   "bytes", bytes);
    cJSON_AddStringToObject(r, "hex",   hex_str);
    return r;
}

static const Tool i2c_tools[] = {
    {"i2c_init",  t_i2c_init,  "Initialise I2C master bus on SDA/SCL pins"},
    {"i2c_scan",  t_i2c_scan,  "Scan I2C bus and return found device addresses"},
    {"i2c_write", t_i2c_write, "Write bytes to an I2C device"},
    {"i2c_read",  t_i2c_read,  "Read bytes from an I2C device"},
};

extern const Driver i2c_driver = {
    .name       = "i2c",
    .version    = "1.0.0",
    .init       = nullptr,
    .tools      = i2c_tools,
    .tool_count = sizeof(i2c_tools) / sizeof(i2c_tools[0]),
};
