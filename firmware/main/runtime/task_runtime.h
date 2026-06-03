#pragma once
#include "esp_err.h"
#include "cJSON.h"

// ── Task info (for manifest) ──────────────────────────────────────────────────

struct TaskInfo {
    char      task_id[32];
    char      description[64];
    char      status[16];   // "RUNNING" | "PAUSED" | "SAFE_STATE"
    uint32_t  uptime_ms;
};

// Fills out[0..max-1] with info on all deployed tasks. Returns count.
int task_runtime_get_list(TaskInfo *out, int max);

// ─────────────────────────────────────────────────────────────────────────────

// Call once after NVS is initialised, after WiFi connects.
// Reloads and restarts all tasks persisted to NVS.
esp_err_t task_runtime_init(void);

// Deploy a task from a JSON string.  Persists to NVS automatically.
esp_err_t task_runtime_deploy(const char *json_str);

// List all running tasks as a cJSON array. Caller must cJSON_Delete.
esp_err_t task_runtime_list(cJSON **out);

esp_err_t task_runtime_pause(const char *task_id);
esp_err_t task_runtime_resume(const char *task_id);
esp_err_t task_runtime_delete(const char *task_id);

// Called by WiFi event handler in main.cpp.
void task_runtime_notify_wifi_connected(void);
void task_runtime_notify_wifi_disconnected(void);
