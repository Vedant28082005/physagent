#include "driver_registry.h"
#include "task_runtime.h"

static cJSON *t_task_deploy(cJSON *a)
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

static cJSON *t_task_list(cJSON * /*args*/)
{
    cJSON *list = nullptr;
    task_runtime_list(&list);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddItemToObject(r, "tasks", list ? list : cJSON_CreateArray());
    return r;
}

static cJSON *t_task_pause(cJSON *a)
{
    cJSON *j = cJSON_GetObjectItem(a, "task_id");
    if (!j || !j->valuestring) return nullptr;
    esp_err_t ret = task_runtime_pause(j->valuestring);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddStringToObject(r, "task_id", j->valuestring);
    return r;
}

static cJSON *t_task_resume(cJSON *a)
{
    cJSON *j = cJSON_GetObjectItem(a, "task_id");
    if (!j || !j->valuestring) return nullptr;
    esp_err_t ret = task_runtime_resume(j->valuestring);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddStringToObject(r, "task_id", j->valuestring);
    return r;
}

static cJSON *t_task_delete(cJSON *a)
{
    cJSON *j = cJSON_GetObjectItem(a, "task_id");
    if (!j || !j->valuestring) return nullptr;
    esp_err_t ret = task_runtime_delete(j->valuestring);
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r,   "success", ret == ESP_OK);
    cJSON_AddStringToObject(r, "task_id", j->valuestring);
    return r;
}

static const Tool task_tools[] = {
    {"task_deploy", t_task_deploy, "Deploy an autonomous task definition to the runtime"},
    {"task_list",   t_task_list,   "List all deployed tasks and their status"},
    {"task_pause",  t_task_pause,  "Pause a running task"},
    {"task_resume", t_task_resume, "Resume a paused task"},
    {"task_delete", t_task_delete, "Delete a task and execute its safe state"},
};

extern const Driver task_driver = {
    .name       = "task",
    .version    = "1.0.0",
    .init       = nullptr,
    .tools      = task_tools,
    .tool_count = sizeof(task_tools) / sizeof(task_tools[0]),
};
