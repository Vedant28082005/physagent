#pragma once

// Runs on Core 1, priority 6.
// Reads McpCommand items from g_command_queue, calls HAL, sends JSON-RPC response.
void mcp_tools_executor_task(void *pvParameters);
