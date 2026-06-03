#include "mcp_tools.h"
#include "mcp_server.h"
#include "hal_gpio.h"
#include "hal_pwm.h"
#include "hal_adc.h"
#include "hal_i2c.h"
#include "task_runtime.h"
#include "manifest_engine.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_mac.h"
#include "esp_chip_info.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstring>
#include <cstdlib>

static const char *TAG = "mcp_tools";

// ── Response helpers ──────────────────────────────────────────────────────────

static void send_result(httpd_handle_t server, int fd, int id, cJSON *result)
{
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(resp, "id", id);
    cJSON_AddItemToObject(resp, "result", result);
    char *s = cJSON_PrintUnformatted(resp);
    cJSON_Delete(resp);
    if (!s) return;

    httpd_ws_frame_t frame = {};
    frame.type    = HTTPD_WS_TYPE_TEXT;
    frame.payload = (uint8_t *)s;
    frame.len     = strlen(s);
    httpd_ws_send_frame_async(server, fd, &frame);
    free(s);
}

static void send_tool_error(httpd_handle_t server, int fd, int id, const char *msg)
{
    cJSON *err  = cJSON_CreateObject();
    cJSON_AddNumberToObject(err, "code",    -32602);
    cJSON_AddStringToObject(err, "message", msg);
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(resp, "id", id);
    cJSON_AddItemToObject(resp, "error", err);
    char *s = cJSON_PrintUnformatted(resp);
    cJSON_Delete(resp);
    if (!s) return;

    httpd_ws_frame_t frame = {};
    frame.type    = HTTPD_WS_TYPE_TEXT;
    frame.payload = (uint8_t *)s;
    frame.len     = strlen(s);
    httpd_ws_send_frame_async(server, fd, &frame);
    free(s);
}

// ── Tool implementations ──────────────────────────────────────────────────────

static cJSON *tool_gpio_configure(cJSON *a)
{
    cJSON *j_pin  = cJSON_GetObjectItem(a, "pin");
    cJSON *j_mode = cJSON_GetObjectItem(a, "mode");
    cJSON *j_pull = cJSON_GetObjectItem(a, "pull");
    if (!j_pin || !j_mode)
        return nullptr;

    int         pin    = (int)j_pin->valuedouble;
    const char *mode_s = j_mode->valuestring ? j_mode->valuestring : "OUTPUT";
    const char *pull_s = (j_pull && j_pull->valuestring) ? j_pull->valuestring : "NONE";

    GpioMode mode = GpioMode::OUTPUT;
    if      (strcmp(mode_s, "INPUT")        == 0) mode = GpioMode::INPUT;
    else if (strcmp(mode_s, "INPUT_OUTPUT") == 0) mode = GpioMode::INPUT_OUTPUT;

    GpioPull pull = GpioPull::NONE;
    if      (strcmp(pull_s, "UP")   == 0) pull = GpioPull::UP;
    else if (strcmp(pull_s, "DOWN") == 0) pull = GpioPull::DOWN;

    esp_err_t ret = hal_gpio_configure(pin, mode, pull);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "pin",  pin);
    cJSON_AddStringToObject(r, "mode", mode_s);
    cJSON_AddStringToObject(r, "pull", pull_s);
    return r;
}

static cJSON *tool_gpio_write(cJSON *a)
{
    cJSON *j_pin   = cJSON_GetObjectItem(a, "pin");
    cJSON *j_level = cJSON_GetObjectItem(a, "level");
    if (!j_pin || !j_level) return nullptr;

    int pin   = (int)j_pin->valuedouble;
    int level = (int)j_level->valuedouble;

    esp_err_t ret = hal_gpio_write(pin, level);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "pin",   pin);
    cJSON_AddNumberToObject(r, "level", level);
    cJSON_AddNumberToObject(r, "timestamp_ms",
        (double)xTaskGetTickCount() * portTICK_PERIOD_MS);
    return r;
}

static cJSON *tool_gpio_read(cJSON *a)
{
    cJSON *j_pin = cJSON_GetObjectItem(a, "pin");
    if (!j_pin) return nullptr;

    int pin   = (int)j_pin->valuedouble;
    int level = hal_gpio_read(pin);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "pin",   pin);
    cJSON_AddNumberToObject(r, "level", level);
    cJSON_AddNumberToObject(r, "timestamp_ms",
        (double)xTaskGetTickCount() * portTICK_PERIOD_MS);
    return r;
}

static cJSON *tool_pwm_configure(cJSON *a)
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
    cJSON_AddBoolToObject(r, "success",         ret == ESP_OK);
    cJSON_AddNumberToObject(r, "channel",        ch);
    cJSON_AddNumberToObject(r, "pin",            pin);
    cJSON_AddNumberToObject(r, "freq_hz",        freq);
    cJSON_AddNumberToObject(r, "resolution_bits", res);
    return r;
}

static cJSON *tool_pwm_set_duty(cJSON *a)
{
    cJSON *j_ch   = cJSON_GetObjectItem(a, "channel");
    cJSON *j_duty = cJSON_GetObjectItem(a, "duty_percent");
    if (!j_ch || !j_duty) return nullptr;

    int   ch   = (int)j_ch->valuedouble;
    float duty = (float)j_duty->valuedouble;

    esp_err_t ret = hal_pwm_set_duty(ch, duty);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success",      ret == ESP_OK);
    cJSON_AddNumberToObject(r, "channel",    ch);
    cJSON_AddNumberToObject(r, "duty_percent", duty);
    return r;
}

static cJSON *tool_pwm_stop(cJSON *a)
{
    cJSON *j_ch = cJSON_GetObjectItem(a, "channel");
    if (!j_ch) return nullptr;

    int ch = (int)j_ch->valuedouble;
    esp_err_t ret = hal_pwm_stop(ch);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "channel", ch);
    return r;
}

static cJSON *tool_adc_read(cJSON *a)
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

static cJSON *tool_manifest_get(cJSON * /*args*/)
{
    return manifest_engine_build();
}

// ── Phase 1b: I2C tools ───────────────────────────────────────────────────────

static cJSON *tool_i2c_init(cJSON *a)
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
    cJSON_AddBoolToObject(r, "success",  ret == ESP_OK);
    cJSON_AddNumberToObject(r, "sda_pin", sda);
    cJSON_AddNumberToObject(r, "scl_pin", scl);
    cJSON_AddNumberToObject(r, "freq_hz", freq);
    return r;
}

static cJSON *tool_i2c_scan(cJSON * /*args*/)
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
    cJSON_AddItemToObject(r, "devices", devs);
    cJSON_AddNumberToObject(r, "count", count);
    return r;
}

static cJSON *tool_i2c_write(cJSON *a)
{
    cJSON *j_addr = cJSON_GetObjectItem(a, "address");
    cJSON *j_data = cJSON_GetObjectItem(a, "data");
    if (!j_addr || !j_data) return nullptr;
    if (!cJSON_IsArray(j_data)) return nullptr;

    uint8_t addr = (uint8_t)j_addr->valuedouble;
    int     len  = cJSON_GetArraySize(j_data);
    if (len <= 0 || len > 64) return nullptr;

    uint8_t buf[64];
    for (int i = 0; i < len; i++) {
        buf[i] = (uint8_t)cJSON_GetArrayItem(j_data, i)->valuedouble;
    }

    esp_err_t ret = hal_i2c_write_raw(addr, buf, len);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "address", addr);
    return r;
}

static cJSON *tool_i2c_read(cJSON *a)
{
    cJSON *j_addr = cJSON_GetObjectItem(a, "address");
    cJSON *j_len  = cJSON_GetObjectItem(a, "length");
    if (!j_addr || !j_len) return nullptr;

    uint8_t   addr = (uint8_t)j_addr->valuedouble;
    int       len  = (int)j_len->valuedouble;
    if (len <= 0 || len > 64) return nullptr;

    uint8_t   buf[64] = {};
    esp_err_t ret     = hal_i2c_read_raw(addr, buf, len);

    cJSON *r    = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success", ret == ESP_OK);
    cJSON_AddNumberToObject(r, "address", addr);

    // Return bytes as decimal array and hex string
    cJSON *bytes = cJSON_CreateArray();
    char   hex_str[len * 3 + 1];
    hex_str[0] = '\0';
    for (int i = 0; i < len; i++) {
        cJSON_AddItemToArray(bytes, cJSON_CreateNumber(buf[i]));
        char h[4];
        snprintf(h, sizeof(h), "%02X ", buf[i]);
        strncat(hex_str, h, sizeof(hex_str) - strlen(hex_str) - 1);
    }
    cJSON_AddItemToObject(r, "bytes", bytes);
    cJSON_AddStringToObject(r, "hex", hex_str);
    return r;
}

// ── Phase 3: Task Runtime tools ──────────────────────────────────────────────

static cJSON *tool_task_deploy(cJSON *a)
{
    cJSON *j = cJSON_GetObjectItem(a, "task_definition_json");
    if (!j || !j->valuestring) return nullptr;

    esp_err_t ret = task_runtime_deploy(j->valuestring);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success", ret == ESP_OK);
    if (ret != ESP_OK) {
        cJSON_AddStringToObject(r, "error",
            ret == ESP_ERR_NO_MEM        ? "No free task slots" :
            ret == ESP_ERR_INVALID_STATE ? "Duplicate task_id"  :
            ret == ESP_ERR_INVALID_ARG   ? "Invalid task JSON"  : "Deploy failed");
    }
    return r;
}

static cJSON *tool_task_list(cJSON * /*args*/)
{
    cJSON *list = nullptr;
    task_runtime_list(&list);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddItemToObject(r, "tasks", list ? list : cJSON_CreateArray());
    return r;
}

static cJSON *tool_task_pause(cJSON *a)
{
    cJSON *j = cJSON_GetObjectItem(a, "task_id");
    if (!j || !j->valuestring) return nullptr;
    esp_err_t ret = task_runtime_pause(j->valuestring);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success", ret == ESP_OK);
    cJSON_AddStringToObject(r, "task_id", j->valuestring);
    return r;
}

static cJSON *tool_task_resume(cJSON *a)
{
    cJSON *j = cJSON_GetObjectItem(a, "task_id");
    if (!j || !j->valuestring) return nullptr;
    esp_err_t ret = task_runtime_resume(j->valuestring);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success", ret == ESP_OK);
    cJSON_AddStringToObject(r, "task_id", j->valuestring);
    return r;
}

static cJSON *tool_task_delete(cJSON *a)
{
    cJSON *j = cJSON_GetObjectItem(a, "task_id");
    if (!j || !j->valuestring) return nullptr;
    esp_err_t ret = task_runtime_delete(j->valuestring);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "success", ret == ESP_OK);
    cJSON_AddStringToObject(r, "task_id", j->valuestring);
    return r;
}

// ── Executor task (Core 1, priority 6) ───────────────────────────────────────

void mcp_tools_executor_task(void *pvParameters)
{
    ESP_LOGI(TAG, "HAL executor running on Core %d", xPortGetCoreID());

    McpCommand cmd;
    while (true) {
        if (xQueueReceive(g_command_queue, &cmd, portMAX_DELAY) != pdTRUE) continue;

        ESP_LOGI(TAG, "Tool: %s  id=%d  fd=%d", cmd.tool, cmd.rpc_id, cmd.sock_fd);

        cJSON *result = nullptr;

        if      (strcmp(cmd.tool, "gpio_configure") == 0) result = tool_gpio_configure(cmd.args);
        else if (strcmp(cmd.tool, "gpio_write")     == 0) result = tool_gpio_write(cmd.args);
        else if (strcmp(cmd.tool, "gpio_read")      == 0) result = tool_gpio_read(cmd.args);
        else if (strcmp(cmd.tool, "pwm_configure")  == 0) result = tool_pwm_configure(cmd.args);
        else if (strcmp(cmd.tool, "pwm_set_duty")   == 0) result = tool_pwm_set_duty(cmd.args);
        else if (strcmp(cmd.tool, "pwm_stop")       == 0) result = tool_pwm_stop(cmd.args);
        else if (strcmp(cmd.tool, "adc_read")       == 0) result = tool_adc_read(cmd.args);
        else if (strcmp(cmd.tool, "manifest_get")   == 0) result = tool_manifest_get(cmd.args);
        else if (strcmp(cmd.tool, "i2c_init")       == 0) result = tool_i2c_init(cmd.args);
        else if (strcmp(cmd.tool, "i2c_scan")       == 0) result = tool_i2c_scan(cmd.args);
        else if (strcmp(cmd.tool, "i2c_write")      == 0) result = tool_i2c_write(cmd.args);
        else if (strcmp(cmd.tool, "i2c_read")       == 0) result = tool_i2c_read(cmd.args);
        else if (strcmp(cmd.tool, "task_deploy")    == 0) result = tool_task_deploy(cmd.args);
        else if (strcmp(cmd.tool, "task_list")      == 0) result = tool_task_list(cmd.args);
        else if (strcmp(cmd.tool, "task_pause")     == 0) result = tool_task_pause(cmd.args);
        else if (strcmp(cmd.tool, "task_resume")    == 0) result = tool_task_resume(cmd.args);
        else if (strcmp(cmd.tool, "task_delete")    == 0) result = tool_task_delete(cmd.args);

        cJSON_Delete(cmd.args);

        if (result) {
            send_result(cmd.server, cmd.sock_fd, cmd.rpc_id, result);
        } else {
            send_tool_error(cmd.server, cmd.sock_fd, cmd.rpc_id,
                             "Unknown tool or invalid parameters");
        }
    }
}
