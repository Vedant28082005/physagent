#pragma once
#include <cstddef>
#include "cJSON.h"
#include "esp_err.h"

// ── Universal tool handler signature ─────────────────────────────────────────
// Every MCP tool — across every driver — has the same shape:
//   takes the parsed "arguments" JSON, returns a result JSON (cJSON object).
// nullptr return means "unknown tool / invalid arguments".
typedef cJSON *(*ToolHandler)(cJSON *args);

struct Tool {
    const char  *name;        // wire name, e.g. "gpio_write"
    ToolHandler  handler;     // function pointer
    const char  *description; // human-readable, surfaced in manifest
};

struct Driver {
    const char *name;        // e.g. "gpio"
    const char *version;     // semver-ish, e.g. "1.0.0"
    esp_err_t (*init)(void); // optional one-shot init, called at boot
    const Tool *tools;
    size_t      tool_count;
};

// ── Public API ────────────────────────────────────────────────────────────────

// Call once at boot. Runs each driver's optional init() in registration order.
void driver_registry_init(void);

// Look up `tool_name` across all drivers and run its handler.
// Returns the handler's result, or nullptr if no tool matches.
cJSON *driver_registry_dispatch(const char *tool_name, cJSON *args);

// Iteration for the manifest engine and any introspection tool.
size_t driver_registry_driver_count(void);
const Driver *driver_registry_driver_at(size_t index);

size_t driver_registry_tool_count(void);
const Tool *driver_registry_tool_at(size_t index);
// Also returns the driver that owns it (out parameter, may be null)
const Tool *driver_registry_tool_at_with_owner(size_t index,
                                                 const Driver **owner_out);
