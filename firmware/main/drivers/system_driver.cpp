#include "driver_registry.h"
#include "manifest_engine.h"

static cJSON *t_manifest_get(cJSON * /*args*/)
{
    return manifest_engine_build();
}

static const Tool system_tools[] = {
    {"manifest_get", t_manifest_get, "Return full live device manifest"},
};

extern const Driver system_driver = {
    .name       = "system",
    .version    = "1.0.0",
    .init       = nullptr,
    .tools      = system_tools,
    .tool_count = sizeof(system_tools) / sizeof(system_tools[0]),
};
