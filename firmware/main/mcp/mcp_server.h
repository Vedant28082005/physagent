#pragma once
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "cJSON.h"

#define MCP_TOOL_NAME_MAX 48

struct McpCommand {
    int            rpc_id;
    int            sock_fd;
    httpd_handle_t server;
    char           tool[MCP_TOOL_NAME_MAX];
    cJSON         *args;   // executor owns this, must cJSON_Delete after use
};

extern QueueHandle_t   g_command_queue;
extern httpd_handle_t  g_mcp_server;

esp_err_t mcp_server_start(void);
