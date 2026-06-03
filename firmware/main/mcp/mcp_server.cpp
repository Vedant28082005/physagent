#include "mcp_server.h"
#include "esp_log.h"
#include <cstring>
#include <cstdlib>

static const char *TAG = "mcp_server";

QueueHandle_t  g_command_queue = nullptr;
httpd_handle_t g_mcp_server    = nullptr;

// ── Helpers ───────────────────────────────────────────────────────────────────

static void send_rpc_response(httpd_handle_t server, int fd,
                               int id, cJSON *result, cJSON *error)
{
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
    if (id >= 0) cJSON_AddNumberToObject(resp, "id", id);
    if (result)  cJSON_AddItemToObject(resp, "result", result);
    if (error)   cJSON_AddItemToObject(resp, "error",  error);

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

static cJSON *make_error(int code, const char *msg)
{
    cJSON *e = cJSON_CreateObject();
    cJSON_AddNumberToObject(e, "code",    code);
    cJSON_AddStringToObject(e, "message", msg);
    return e;
}

// ── WebSocket handler (runs in httpd task, Core 0) ────────────────────────────

static esp_err_t ws_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        ESP_LOGI(TAG, "Client connected");
        return ESP_OK;
    }

    // Probe frame length.
    httpd_ws_frame_t pkt = {};
    pkt.type = HTTPD_WS_TYPE_TEXT;
    esp_err_t ret = httpd_ws_recv_frame(req, &pkt, 0);
    if (ret != ESP_OK || pkt.len == 0) return ret;

    uint8_t *buf = (uint8_t *)calloc(1, pkt.len + 1);
    if (!buf) return ESP_ERR_NO_MEM;
    pkt.payload = buf;
    ret = httpd_ws_recv_frame(req, &pkt, pkt.len);
    if (ret != ESP_OK) { free(buf); return ret; }

    int fd = httpd_req_to_sockfd(req);
    ESP_LOGD(TAG, "RX [%d]: %s", fd, (char *)buf);

    cJSON *root = cJSON_Parse((char *)buf);
    free(buf);

    if (!root) {
        send_rpc_response(req->handle, fd, -1, nullptr, make_error(-32700, "Parse error"));
        return ESP_OK;
    }

    cJSON      *j_id     = cJSON_GetObjectItem(root, "id");
    cJSON      *j_method = cJSON_GetObjectItem(root, "method");
    int         rpc_id   = j_id ? (int)j_id->valuedouble : -1;
    const char *method   = (j_method && j_method->valuestring) ? j_method->valuestring : "";

    // ── initialize ─────────────────────────────────────────────────────────
    if (strcmp(method, "initialize") == 0) {
        cJSON *result = cJSON_CreateObject();
        cJSON_AddStringToObject(result, "protocolVersion", "2024-11-05");
        cJSON *info = cJSON_CreateObject();
        cJSON_AddStringToObject(info, "name",    "physagent-core");
        cJSON_AddStringToObject(info, "version", "0.1.0");
        cJSON_AddItemToObject(result, "serverInfo", info);
        cJSON *caps = cJSON_CreateObject();
        cJSON_AddItemToObject(caps, "tools", cJSON_CreateObject());
        cJSON_AddItemToObject(result, "capabilities", caps);
        send_rpc_response(req->handle, fd, rpc_id, result, nullptr);
        cJSON_Delete(root);
        return ESP_OK;
    }

    // ── tools/list ─────────────────────────────────────────────────────────
    if (strcmp(method, "tools/list") == 0) {
        struct ToolDef { const char *name; const char *desc; };
        static const ToolDef defs[] = {
            {"gpio_configure", "Configure GPIO pin mode and pull resistor"},
            {"gpio_write",     "Set a GPIO pin high (1) or low (0)"},
            {"gpio_read",      "Read a GPIO pin level"},
            {"pwm_configure",  "Configure LEDC PWM channel on a pin"},
            {"pwm_set_duty",   "Set PWM duty cycle 0.0–100.0%"},
            {"pwm_stop",       "Stop a PWM channel and set output low"},
            {"adc_read",       "Read ADC channel, returns millivolts + raw"},
            {"manifest_get",   "Return full device capability document"},
        };
        cJSON *tools = cJSON_CreateArray();
        for (auto &d : defs) {
            cJSON *t = cJSON_CreateObject();
            cJSON_AddStringToObject(t, "name",        d.name);
            cJSON_AddStringToObject(t, "description", d.desc);
            cJSON *schema = cJSON_CreateObject();
            cJSON_AddStringToObject(schema, "type", "object");
            cJSON_AddItemToObject(t, "inputSchema", schema);
            cJSON_AddItemToArray(tools, t);
        }
        cJSON *result = cJSON_CreateObject();
        cJSON_AddItemToObject(result, "tools", tools);
        send_rpc_response(req->handle, fd, rpc_id, result, nullptr);
        cJSON_Delete(root);
        return ESP_OK;
    }

    // ── tools/call ─────────────────────────────────────────────────────────
    if (strcmp(method, "tools/call") == 0) {
        cJSON *params = cJSON_GetObjectItem(root, "params");
        cJSON *j_name = params ? cJSON_GetObjectItem(params, "name")      : nullptr;
        cJSON *j_args = params ? cJSON_GetObjectItem(params, "arguments") : nullptr;

        if (!j_name || !j_name->valuestring) {
            send_rpc_response(req->handle, fd, rpc_id, nullptr,
                               make_error(-32602, "Missing tool name"));
            cJSON_Delete(root);
            return ESP_OK;
        }

        McpCommand cmd = {};
        cmd.rpc_id  = rpc_id;
        cmd.sock_fd = fd;
        cmd.server  = req->handle;
        strncpy(cmd.tool, j_name->valuestring, MCP_TOOL_NAME_MAX - 1);
        // Detach args so they survive after root is deleted.
        cmd.args = j_args
            ? cJSON_DetachItemFromObject(params, "arguments")
            : cJSON_CreateObject();

        if (xQueueSend(g_command_queue, &cmd, pdMS_TO_TICKS(200)) != pdTRUE) {
            cJSON_Delete(cmd.args);
            send_rpc_response(req->handle, fd, rpc_id, nullptr,
                               make_error(-32603, "Command queue full"));
        }
        cJSON_Delete(root);
        return ESP_OK;
    }

    // ── unknown method ──────────────────────────────────────────────────────
    send_rpc_response(req->handle, fd, rpc_id, nullptr,
                       make_error(-32601, "Method not found"));
    cJSON_Delete(root);
    return ESP_OK;
}

static const httpd_uri_t ws_uri = {
    .uri          = "/ws",
    .method       = HTTP_GET,
    .handler      = ws_handler,
    .user_ctx     = nullptr,
    .is_websocket = true,
};

// ── Public ────────────────────────────────────────────────────────────────────

esp_err_t mcp_server_start(void)
{
    g_command_queue = xQueueCreate(16, sizeof(McpCommand));
    if (!g_command_queue) return ESP_ERR_NO_MEM;

    httpd_config_t cfg  = HTTPD_DEFAULT_CONFIG();
    cfg.server_port     = 8765;
    cfg.core_id         = 0;
    cfg.task_priority   = 4;
    cfg.stack_size      = 8192;
    cfg.max_open_sockets = 4;
    cfg.lru_purge_enable = true;

    esp_err_t ret = httpd_start(&g_mcp_server, &cfg);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "httpd_start failed: %d", ret); return ret; }

    ESP_ERROR_CHECK(httpd_register_uri_handler(g_mcp_server, &ws_uri));
    ESP_LOGI(TAG, "MCP server ready — ws://<ip>:8765/ws");
    return ESP_OK;
}
