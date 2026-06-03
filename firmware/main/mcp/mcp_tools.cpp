// MCP executor task — pulls McpCommand items off g_command_queue, dispatches
// to the right tool via the driver registry, and sends the JSON-RPC response.
// All tool implementations live under main/drivers/, one file per family.

#include "mcp_tools.h"
#include "mcp_server.h"
#include "driver_registry.h"
#include "cJSON.h"
#include "esp_log.h"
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
    cJSON_AddNumberToObject(resp, "id",      id);
    cJSON_AddItemToObject  (resp, "result",  result);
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
    cJSON_AddNumberToObject(err,  "code",    -32602);
    cJSON_AddStringToObject(err,  "message", msg);
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(resp, "id",      id);
    cJSON_AddItemToObject  (resp, "error",   err);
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

// ── Executor task (Core 1, priority 6) ───────────────────────────────────────

void mcp_tools_executor_task(void *pvParameters)
{
    ESP_LOGI(TAG, "HAL executor running on Core %d", xPortGetCoreID());

    McpCommand cmd;
    while (true) {
        if (xQueueReceive(g_command_queue, &cmd, portMAX_DELAY) != pdTRUE) continue;

        ESP_LOGI(TAG, "Tool: %s  id=%d  fd=%d", cmd.tool, cmd.rpc_id, cmd.sock_fd);

        cJSON *result = driver_registry_dispatch(cmd.tool, cmd.args);
        cJSON_Delete(cmd.args);

        if (result) {
            send_result(cmd.server, cmd.sock_fd, cmd.rpc_id, result);
        } else {
            send_tool_error(cmd.server, cmd.sock_fd, cmd.rpc_id,
                             "Unknown tool or invalid parameters");
        }
    }
}
