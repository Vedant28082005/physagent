#include "task_runtime.h"
#include "task_types.h"
#include "hal_gpio.h"
#include "hal_pwm.h"
#include "hal_adc.h"
#include "cJSON.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <cstring>
#include <cstdlib>

static const char *TAG = "task_rt";

#define NVS_NS        "task_rt"
#define SAFE_STATE_TIMEOUT_MS 5000

// ── Registry ──────────────────────────────────────────────────────────────────

struct TaskEntry {
    bool           valid;
    TaskDef        def;
    TaskHandle_t   handle;
    volatile TaskStatus status;
    volatile bool  in_safe_state;
    char          *json_str;   // heap-allocated original JSON for NVS persistence
    int            nvs_slot;   // 0–7
    TickType_t     start_tick; // for uptime_ms calculation
};

static TaskEntry         s_entries[MAX_RUNTIME_TASKS];
static SemaphoreHandle_t s_mutex = nullptr;

// WiFi state (written by main.cpp callbacks, read by task loops)
static volatile bool       s_wifi_connected      = true;
static volatile TickType_t s_wifi_disconnect_tick = 0;

// ── WiFi state notifications ──────────────────────────────────────────────────

void task_runtime_notify_wifi_connected(void)
{
    s_wifi_connected = true;
}

void task_runtime_notify_wifi_disconnected(void)
{
    if (s_wifi_connected) {
        s_wifi_disconnect_tick = xTaskGetTickCount();
    }
    s_wifi_connected = false;
}

// ── NVS helpers ───────────────────────────────────────────────────────────────

static esp_err_t nvs_save(int slot, const char *json)
{
    nvs_handle_t h;
    esp_err_t ret = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (ret != ESP_OK) return ret;
    char key[8];
    snprintf(key, sizeof(key), "tj%d", slot);
    ret = nvs_set_str(h, key, json);
    if (ret == ESP_OK) ret = nvs_commit(h);
    nvs_close(h);
    return ret;
}

static esp_err_t nvs_erase(int slot)
{
    nvs_handle_t h;
    esp_err_t ret = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (ret != ESP_OK) return ret;
    char key[8];
    snprintf(key, sizeof(key), "tj%d", slot);
    nvs_erase_key(h, key);
    ret = nvs_commit(h);
    nvs_close(h);
    return ret;
}

// ── JSON parser ───────────────────────────────────────────────────────────────

static esp_err_t parse_task_def(const char *json_str, TaskDef *def)
{
    memset(def, 0, sizeof(TaskDef));
    cJSON *root = cJSON_Parse(json_str);
    if (!root) return ESP_ERR_INVALID_ARG;

    cJSON *j;

    j = cJSON_GetObjectItem(root, "task_id");
    if (!j || !j->valuestring) { cJSON_Delete(root); return ESP_ERR_INVALID_ARG; }
    strncpy(def->task_id, j->valuestring, TASK_ID_MAX - 1);

    j = cJSON_GetObjectItem(root, "version");
    def->version = j ? (int)j->valuedouble : 1;

    j = cJSON_GetObjectItem(root, "description");
    if (j && j->valuestring) strncpy(def->description, j->valuestring, TASK_DESC_MAX - 1);

    // sources
    cJSON *arr = cJSON_GetObjectItem(root, "sources");
    def->source_count = 0;
    if (cJSON_IsArray(arr)) {
        cJSON *item = nullptr;
        cJSON_ArrayForEach(item, arr) {
            if (def->source_count >= MAX_SOURCES) break;
            SourceDef &s = def->sources[def->source_count];

            j = cJSON_GetObjectItem(item, "id");
            if (j && j->valuestring) strncpy(s.id, j->valuestring, SOURCE_ID_MAX - 1);

            j = cJSON_GetObjectItem(item, "type");
            const char *t = (j && j->valuestring) ? j->valuestring : "";
            if      (strcmp(t, "gpio_read")     == 0) s.type = SourceType::GPIO_READ;
            else if (strcmp(t, "adc_periodic")  == 0) s.type = SourceType::ADC_PERIODIC;
            else continue;

            j = cJSON_GetObjectItem(item, "pin");
            s.pin = j ? (int)j->valuedouble : 0;

            j = cJSON_GetObjectItem(item, "channel");
            s.channel = j ? (int)j->valuedouble : 0;

            j = cJSON_GetObjectItem(item, "attenuation");
            const char *att = (j && j->valuestring) ? j->valuestring : "11db";
            s.attenuation = (strcmp(att, "0db") == 0) ? 0 : (strcmp(att, "6db") == 0) ? 6 : 11;

            j = cJSON_GetObjectItem(item, "interval_ms");
            s.interval_ms = j ? (uint32_t)j->valuedouble : 100;

            def->source_count++;
        }
    }

    // actions
    arr = cJSON_GetObjectItem(root, "actions");
    def->action_count = 0;
    if (cJSON_IsArray(arr)) {
        cJSON *item = nullptr;
        cJSON_ArrayForEach(item, arr) {
            if (def->action_count >= MAX_ACTIONS) break;
            ActionDef &a = def->actions[def->action_count];

            j = cJSON_GetObjectItem(item, "id");
            if (j && j->valuestring) strncpy(a.id, j->valuestring, ACTION_ID_MAX - 1);

            j = cJSON_GetObjectItem(item, "type");
            const char *t = (j && j->valuestring) ? j->valuestring : "";
            if      (strcmp(t, "gpio_write")     == 0) a.type = ActionType::GPIO_WRITE;
            else if (strcmp(t, "gpio_configure") == 0) a.type = ActionType::GPIO_CONFIGURE;
            else if (strcmp(t, "pwm_set_duty")   == 0) a.type = ActionType::PWM_SET_DUTY;
            else if (strcmp(t, "pwm_configure")  == 0) a.type = ActionType::PWM_CONFIGURE;
            else continue;

            j = cJSON_GetObjectItem(item, "pin");
            a.pin = j ? (int)j->valuedouble : 0;

            j = cJSON_GetObjectItem(item, "level");
            a.level = j ? (int)j->valuedouble : 0;

            j = cJSON_GetObjectItem(item, "mode");
            const char *mode_s = (j && j->valuestring) ? j->valuestring : "OUTPUT";
            a.gpio_mode = (strcmp(mode_s, "INPUT") == 0) ? 0 :
                          (strcmp(mode_s, "INPUT_OUTPUT") == 0) ? 2 : 1;

            j = cJSON_GetObjectItem(item, "pull");
            const char *pull_s = (j && j->valuestring) ? j->valuestring : "NONE";
            a.pull = (strcmp(pull_s, "UP")   == 0) ? GpioPullDef::UP :
                     (strcmp(pull_s, "DOWN") == 0) ? GpioPullDef::DOWN : GpioPullDef::NONE;

            j = cJSON_GetObjectItem(item, "channel");
            a.pwm_channel = j ? (int)j->valuedouble : 0;

            j = cJSON_GetObjectItem(item, "duty_percent");
            a.duty_percent = j ? (float)j->valuedouble : 0.0f;

            j = cJSON_GetObjectItem(item, "freq_hz");
            a.freq_hz = j ? (uint32_t)j->valuedouble : 20000;

            j = cJSON_GetObjectItem(item, "resolution_bits");
            a.resolution_bits = j ? (int)j->valuedouble : 10;

            def->action_count++;
        }
    }

    // safety
    cJSON *safety = cJSON_GetObjectItem(root, "safety");
    def->has_safety = (safety != nullptr);
    if (def->has_safety) {
        j = cJSON_GetObjectItem(safety, "max_pwm_duty");
        def->safety.max_pwm_duty = j ? (float)j->valuedouble : 90.0f;

        cJSON *sa_arr = cJSON_GetObjectItem(safety, "safe_state_on_disconnect");
        def->safety.safe_state_count = 0;
        if (cJSON_IsArray(sa_arr)) {
            cJSON *item = nullptr;
            cJSON_ArrayForEach(item, sa_arr) {
                if (def->safety.safe_state_count >= MAX_SAFE_ACTIONS) break;
                SafeAction &sa = def->safety.safe_state[def->safety.safe_state_count];

                j = cJSON_GetObjectItem(item, "type");
                const char *t = (j && j->valuestring) ? j->valuestring : "";
                if      (strcmp(t, "gpio_write")  == 0) sa.type = ActionType::GPIO_WRITE;
                else if (strcmp(t, "pwm_set_duty") == 0) sa.type = ActionType::PWM_SET_DUTY;
                else continue;

                j = cJSON_GetObjectItem(item, "pin");
                sa.pin = j ? (int)j->valuedouble : 0;
                j = cJSON_GetObjectItem(item, "level");
                sa.level = j ? (int)j->valuedouble : 0;
                j = cJSON_GetObjectItem(item, "channel");
                sa.pwm_channel = j ? (int)j->valuedouble : 0;
                j = cJSON_GetObjectItem(item, "duty_percent");
                sa.duty_percent = j ? (float)j->valuedouble : 0.0f;

                def->safety.safe_state_count++;
            }
        }
    }

    // toggle (optional periodic blink)
    def->has_toggle    = false;
    def->toggle_on_ms  = 0;
    def->toggle_off_ms = 0;
    cJSON *toggle = cJSON_GetObjectItem(root, "toggle");
    if (toggle) {
        j = cJSON_GetObjectItem(toggle, "pin");
        if (j) {
            def->has_toggle = true;
            def->toggle_pin = (int)j->valuedouble;
            j = cJSON_GetObjectItem(toggle, "interval_ms");
            def->toggle_interval_ms = j ? (uint32_t)j->valuedouble : 1000;
            // Asymmetric on/off times — override interval_ms if present
            j = cJSON_GetObjectItem(toggle, "on_ms");
            if (j) def->toggle_on_ms = (uint32_t)j->valuedouble;
            j = cJSON_GetObjectItem(toggle, "off_ms");
            if (j) def->toggle_off_ms = (uint32_t)j->valuedouble;
        }
    }

    cJSON_Delete(root);
    return ESP_OK;
}

// ── HAL execution helpers ─────────────────────────────────────────────────────

static void exec_action(const ActionDef &a, float max_pwm)
{
    switch (a.type) {
        case ActionType::GPIO_CONFIGURE: {
            GpioMode m = (a.gpio_mode == 0) ? GpioMode::INPUT :
                         (a.gpio_mode == 2) ? GpioMode::INPUT_OUTPUT : GpioMode::OUTPUT;
            GpioPull p = (a.pull == GpioPullDef::UP)   ? GpioPull::UP :
                         (a.pull == GpioPullDef::DOWN) ? GpioPull::DOWN : GpioPull::NONE;
            hal_gpio_configure(a.pin, m, p);
            break;
        }
        case ActionType::GPIO_WRITE:
            hal_gpio_write(a.pin, a.level);
            break;
        case ActionType::PWM_CONFIGURE:
            hal_pwm_configure(a.pwm_channel, a.pin, a.freq_hz, a.resolution_bits);
            break;
        case ActionType::PWM_SET_DUTY: {
            float duty = (a.duty_percent > max_pwm) ? max_pwm : a.duty_percent;
            hal_pwm_set_duty(a.pwm_channel, duty);
            break;
        }
    }
}

static void exec_safe_state(const TaskDef &def)
{
    for (int i = 0; i < def.safety.safe_state_count; i++) {
        const SafeAction &sa = def.safety.safe_state[i];
        if      (sa.type == ActionType::GPIO_WRITE)  hal_gpio_write(sa.pin, sa.level);
        else if (sa.type == ActionType::PWM_SET_DUTY) hal_pwm_set_duty(sa.pwm_channel, sa.duty_percent);
    }
}

// ── Task execution loop (Core 1) ──────────────────────────────────────────────

static void task_exec_fn(void *pvParameters)
{
    TaskEntry *e    = (TaskEntry *)pvParameters;
    TaskDef   &def  = e->def;
    float max_pwm   = def.has_safety ? def.safety.max_pwm_duty : 100.0f;

    ESP_LOGI(TAG, "Task '%s' starting on Core %d", def.task_id, xPortGetCoreID());

    // Setup phase: run configure-type actions once
    for (int i = 0; i < def.action_count; i++) {
        if (def.actions[i].type == ActionType::GPIO_CONFIGURE ||
            def.actions[i].type == ActionType::PWM_CONFIGURE) {
            exec_action(def.actions[i], max_pwm);
        }
    }

    TickType_t last_src_tick[MAX_SOURCES] = {};
    bool was_in_safe_state = false;

    // Toggle (blink) state
    TickType_t last_toggle_tick = xTaskGetTickCount();
    int        toggle_level     = 0;

    while (true) {
        TickType_t now = xTaskGetTickCount();

        // ── Safe state monitoring ─────────────────────────────────────────
        if (!s_wifi_connected && def.has_safety) {
            uint32_t ms_off = (uint32_t)((now - s_wifi_disconnect_tick) * portTICK_PERIOD_MS);
            if (ms_off >= SAFE_STATE_TIMEOUT_MS && !e->in_safe_state) {
                ESP_LOGW(TAG, "'%s' WiFi lost >%ds → safe state",
                         def.task_id, SAFE_STATE_TIMEOUT_MS / 1000);
                exec_safe_state(def);
                e->in_safe_state = true;
                e->status        = TaskStatus::SAFE_STATE;
            }
        }

        if (s_wifi_connected && e->in_safe_state) {
            // WiFi restored: re-run setup and resume
            ESP_LOGI(TAG, "'%s' WiFi restored — resuming", def.task_id);
            for (int i = 0; i < def.action_count; i++) {
                if (def.actions[i].type == ActionType::GPIO_CONFIGURE ||
                    def.actions[i].type == ActionType::PWM_CONFIGURE) {
                    exec_action(def.actions[i], max_pwm);
                }
            }
            e->in_safe_state = false;
            e->status        = TaskStatus::RUNNING;
        }

        // Skip loop body if paused or in safe state
        if (e->status == TaskStatus::PAUSED || e->in_safe_state) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        // ── Source reads ──────────────────────────────────────────────────
        for (int i = 0; i < def.source_count; i++) {
            const SourceDef &src = def.sources[i];
            uint32_t elapsed = (uint32_t)((now - last_src_tick[i]) * portTICK_PERIOD_MS);
            if (elapsed < src.interval_ms) continue;
            last_src_tick[i] = now;

            switch (src.type) {
                case SourceType::ADC_PERIODIC: {
                    AdcAtten att = (src.attenuation == 0) ? AdcAtten::ATT_0DB :
                                   (src.attenuation == 6) ? AdcAtten::ATT_6DB : AdcAtten::ATT_11DB;
                    hal_adc_configure(src.channel, att);
                    int mv = hal_adc_read_mv(src.channel);
                    ESP_LOGD(TAG, "'%s' src[%d] adc ch%d = %dmV", def.task_id, i, src.channel, mv);
                    break;
                }
                case SourceType::GPIO_READ: {
                    int lvl = hal_gpio_read(src.pin);
                    ESP_LOGD(TAG, "'%s' src[%d] gpio %d = %d", def.task_id, i, src.pin, lvl);
                    break;
                }
            }
        }

        // ── Action execution (control actions only) ───────────────────────
        for (int i = 0; i < def.action_count; i++) {
            const ActionDef &a = def.actions[i];
            if (a.type == ActionType::GPIO_WRITE || a.type == ActionType::PWM_SET_DUTY) {
                // Don't fight the toggle on its pin
                if (def.has_toggle && a.type == ActionType::GPIO_WRITE &&
                    a.pin == def.toggle_pin) continue;
                exec_action(a, max_pwm);
            }
        }

        // ── Periodic toggle (blink) — supports asymmetric on/off ─────────
        if (def.has_toggle) {
            uint32_t since = (uint32_t)((now - last_toggle_tick) * portTICK_PERIOD_MS);
            uint32_t threshold;
            if (def.toggle_on_ms > 0 || def.toggle_off_ms > 0) {
                // Asymmetric: time-in-current-state depends on current level
                threshold = toggle_level ? def.toggle_on_ms : def.toggle_off_ms;
                if (threshold == 0) threshold = def.toggle_interval_ms;
            } else {
                threshold = def.toggle_interval_ms;
            }
            if (since >= threshold) {
                toggle_level = !toggle_level;
                hal_gpio_write(def.toggle_pin, toggle_level);
                last_toggle_tick = now;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(20));  // 20ms loop for responsive toggling
    }
}

// ── Internal deploy (shared by task_runtime_deploy and boot restore) ──────────

static esp_err_t deploy_entry(int slot, const char *json_str)
{
    TaskEntry *e = &s_entries[slot];

    esp_err_t ret = parse_task_def(json_str, &e->def);
    if (ret != ESP_OK) return ret;

    // Check for duplicate task_id
    for (int i = 0; i < MAX_RUNTIME_TASKS; i++) {
        if (i == slot) continue;
        if (s_entries[i].valid &&
            strcmp(s_entries[i].def.task_id, e->def.task_id) == 0) {
            ESP_LOGE(TAG, "Duplicate task_id '%s'", e->def.task_id);
            return ESP_ERR_INVALID_STATE;
        }
    }

    e->json_str    = strdup(json_str);
    e->nvs_slot    = slot;
    e->status      = TaskStatus::RUNNING;
    e->in_safe_state = false;
    e->start_tick  = xTaskGetTickCount();
    e->valid       = true;

    char tname[TASK_ID_MAX + 4];
    snprintf(tname, sizeof(tname), "rt_%s", e->def.task_id);
    xTaskCreatePinnedToCore(task_exec_fn, tname, 4096, e, 5, &e->handle, 1);

    ESP_LOGI(TAG, "Deployed '%s' in slot %d", e->def.task_id, slot);
    return ESP_OK;
}

// ── Public API ────────────────────────────────────────────────────────────────

esp_err_t task_runtime_init(void)
{
    s_mutex = xSemaphoreCreateMutex();
    memset(s_entries, 0, sizeof(s_entries));

    nvs_handle_t h;
    esp_err_t ret = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (ret == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "No persisted tasks found");
        return ESP_OK;
    }
    if (ret != ESP_OK) return ret;

    int restored = 0;
    for (int slot = 0; slot < MAX_RUNTIME_TASKS; slot++) {
        char key[8];
        snprintf(key, sizeof(key), "tj%d", slot);
        size_t len = 0;
        if (nvs_get_str(h, key, nullptr, &len) != ESP_OK) continue;

        char *buf = (char *)malloc(len);
        if (!buf) continue;
        if (nvs_get_str(h, key, buf, &len) == ESP_OK) {
            if (deploy_entry(slot, buf) == ESP_OK) restored++;
        }
        free(buf);
    }

    nvs_close(h);
    ESP_LOGI(TAG, "Restored %d task(s) from NVS", restored);
    return ESP_OK;
}

esp_err_t task_runtime_deploy(const char *json_str)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    // Find a free slot
    int slot = -1;
    for (int i = 0; i < MAX_RUNTIME_TASKS; i++) {
        if (!s_entries[i].valid) { slot = i; break; }
    }
    if (slot < 0) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t ret = deploy_entry(slot, json_str);
    if (ret == ESP_OK) {
        nvs_save(slot, json_str);
    }

    xSemaphoreGive(s_mutex);
    return ret;
}

esp_err_t task_runtime_list(cJSON **out)
{
    *out = cJSON_CreateArray();
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    for (int i = 0; i < MAX_RUNTIME_TASKS; i++) {
        TaskEntry &e = s_entries[i];
        if (!e.valid) continue;

        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "task_id",     e.def.task_id);
        cJSON_AddStringToObject(item, "description", e.def.description);
        const char *status_s =
            (e.status == TaskStatus::PAUSED)     ? "PAUSED" :
            (e.status == TaskStatus::SAFE_STATE) ? "SAFE_STATE" : "RUNNING";
        cJSON_AddStringToObject(item, "status", status_s);
        cJSON_AddNumberToObject(item, "nvs_slot", e.nvs_slot);
        cJSON_AddItemToArray(*out, item);
    }

    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t task_runtime_pause(const char *task_id)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < MAX_RUNTIME_TASKS; i++) {
        if (s_entries[i].valid &&
            strcmp(s_entries[i].def.task_id, task_id) == 0) {
            s_entries[i].status = TaskStatus::PAUSED;
            xSemaphoreGive(s_mutex);
            ESP_LOGI(TAG, "Paused '%s'", task_id);
            return ESP_OK;
        }
    }
    xSemaphoreGive(s_mutex);
    return ESP_ERR_NOT_FOUND;
}

esp_err_t task_runtime_resume(const char *task_id)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < MAX_RUNTIME_TASKS; i++) {
        TaskEntry &e = s_entries[i];
        if (e.valid && strcmp(e.def.task_id, task_id) == 0) {
            e.status       = TaskStatus::RUNNING;
            e.in_safe_state = false;
            xSemaphoreGive(s_mutex);
            ESP_LOGI(TAG, "Resumed '%s'", task_id);
            return ESP_OK;
        }
    }
    xSemaphoreGive(s_mutex);
    return ESP_ERR_NOT_FOUND;
}

int task_runtime_get_list(TaskInfo *out, int max)
{
    int count = 0;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < MAX_RUNTIME_TASKS && count < max; i++) {
        TaskEntry &e = s_entries[i];
        if (!e.valid) continue;
        strncpy(out[count].task_id,     e.def.task_id,     sizeof(out[count].task_id) - 1);
        strncpy(out[count].description, e.def.description, sizeof(out[count].description) - 1);
        const char *s = (e.status == TaskStatus::PAUSED)     ? "PAUSED" :
                        (e.status == TaskStatus::SAFE_STATE) ? "SAFE_STATE" : "RUNNING";
        strncpy(out[count].status, s, sizeof(out[count].status) - 1);
        out[count].uptime_ms = (uint32_t)((xTaskGetTickCount() - e.start_tick) * portTICK_PERIOD_MS);
        count++;
    }
    xSemaphoreGive(s_mutex);
    return count;
}

esp_err_t task_runtime_delete(const char *task_id)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < MAX_RUNTIME_TASKS; i++) {
        TaskEntry &e = s_entries[i];
        if (!e.valid || strcmp(e.def.task_id, task_id) != 0) continue;

        // Execute safe state before stopping
        if (e.def.has_safety) {
            exec_safe_state(e.def);
            ESP_LOGI(TAG, "Safe state executed for '%s'", task_id);
        }

        // Delete the FreeRTOS task
        if (e.handle) {
            vTaskDelete(e.handle);
            e.handle = nullptr;
        }

        // Remove from NVS
        nvs_erase(e.nvs_slot);

        // Free heap memory
        if (e.json_str) { free(e.json_str); e.json_str = nullptr; }

        // Clear registry slot
        memset(&e, 0, sizeof(TaskEntry));

        xSemaphoreGive(s_mutex);
        ESP_LOGI(TAG, "Deleted '%s'", task_id);
        return ESP_OK;
    }
    xSemaphoreGive(s_mutex);
    return ESP_ERR_NOT_FOUND;
}
