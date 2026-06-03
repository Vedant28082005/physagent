#pragma once
#include "cJSON.h"

// Builds and returns a cJSON object representing live device state.
// Includes: system info, configured GPIO pins, PWM channels, ADC channels,
// running tasks, and tool list.
// Caller must cJSON_Delete() the returned object.
cJSON *manifest_engine_build(void);
