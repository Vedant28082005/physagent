# PhysAgent Core — Progress Log

## Phase 0 — Environment + Board Verification ✅ COMPLETE

**Date:** 2026-06-02

### What was built
- ESP-IDF v5.2.3 installed at `C:\Users\sutar\esp\esp-idf`
- Toolchain at `C:\esp-idf\tools\xtensa-esp-elf\`
- Python venv at `C:\esp-idf\python_env\idf5.2_py3.11_env`
- Firmware project skeleton at `C:\Desktop\Physagent\firmware\`

### Files created
- `firmware/CMakeLists.txt` — top-level IDF project
- `firmware/sdkconfig.defaults` — WiFi credentials + HTTPD_WS_SUPPORT=y
- `firmware/main/CMakeLists.txt` — main component
- `firmware/main/main.cpp` — WiFi station + WebSocket echo server
- `firmware/main/Kconfig.projbuild` — declares CONFIG_EXAMPLE_WIFI_SSID/PASS

### Verified working
- `idf.py build` → 932/932 objects, zero errors
- Flashed to ESP32-D0WD-V3 (rev 3.1) on COM3
- Board connected to WiFi `iot1`, got IP `10.117.137.33`
- Python `websockets` client sent "ping" → received **"ECHO: ping"** ✅

---

## Phase 1 — Hardware Abstraction Layer ✅ COMPLETE

**Date:** 2026-06-02

### What was built
Four HAL modules wrapping ESP-IDF drivers:

#### hal_gpio
- `hal_gpio_configure(pin, mode, pull)` — INPUT / OUTPUT / INPUT_OUTPUT
- `hal_gpio_write(pin, level)`
- `hal_gpio_read(pin) → int`
- `hal_gpio_set_interrupt(pin, edge, callback)` — ISR posts to FreeRTOS queue, worker task calls callback
- Thread-safe: ISR service installed once via `gpio_install_isr_service`

#### hal_pwm
- `hal_pwm_configure(channel, pin, freq_hz, resolution_bits)` — uses LEDC peripheral
- `hal_pwm_set_duty(channel, duty_percent)` — 0.0–100.0%
- `hal_pwm_stop(channel)`
- Default motor frequency: 20 kHz, 10-bit resolution
- Frequency and resolution explicitly configurable, never hardcoded

#### hal_adc
- `hal_adc_configure(channel, attenuation)` — 0dB / 6dB / 11dB
- `hal_adc_read_mv(channel) → int` — calibrated millivolts via `esp_adc_cal_characterize`
- `hal_adc_read_raw(channel) → int`
- Calibration applied per channel, ±5% accuracy

### Files created
- `firmware/main/hal/hal_gpio.h` + `hal_gpio.cpp`
- `firmware/main/hal/hal_pwm.h` + `hal_pwm.cpp`
- `firmware/main/hal/hal_adc.h` + `hal_adc.cpp`
- `firmware/main/CMakeLists.txt` updated to include HAL sources

### Build result
- `idf.py build` → clean compile, zero errors

---

## Phase 2 — MCP WebSocket Server ✅ COMPLETE

**Date:** 2026-06-02

### What was built
JSON-RPC 2.0 WebSocket server on port 8765 with 8 core tools.

### Files created
- `firmware/main/mcp/mcp_server.h` + `mcp_server.cpp` — httpd WebSocket handler, JSON-RPC parser, command queue
- `firmware/main/mcp/mcp_tools.h` + `mcp_tools.cpp` — HAL executor task, 8 tool handlers
- `firmware/main/main.cpp` — updated task map (wifi Core 0, httpd Core 0, executor Core 1, watchdog Core 1)

### FreeRTOS task structure
- Core 0: `wifi_task` (pri 5), `httpd` MCP server task (pri 4)
- Core 1: `hal_executor_task` (pri 6), `watchdog_task` (pri 7)
- `g_command_queue` depth 16

### Verified output
```
initialize: {'name': 'physagent-core', 'version': '0.1.0'}
tools: ['gpio_configure', 'gpio_write', 'gpio_read', 'pwm_configure', 'pwm_set_duty', 'pwm_stop', 'adc_read', 'manifest_get']
chip: ESP32  heap: 204804
gpio_configure: {'success': True, 'pin': 2, 'mode': 'OUTPUT', 'pull': 'NONE'}
gpio_write:     {'success': True, 'pin': 2, 'level': 1}
gpio_read:      {'pin': 2, 'level': 0}   ← expected on pin 2 (output read quirk)
pwm_configure:  {'success': True, 'channel': 0, 'pin': 25, 'freq_hz': 20000}
pwm_set_duty:   {'success': True, 'channel': 0, 'duty_percent': 50}
adc_read:       {'channel': 0, 'millivolts': 142, 'raw': 0}
pwm_stop:       {'success': True, 'channel': 0}
✓ All 8 tools responded.
```

---

## Phase 3 — Task Runtime ✅ COMPLETE

**Date:** 2026-06-02

### What was built
On-device FreeRTOS task interpreter — the core innovation of PhysAgent.

### Files created
- `firmware/main/runtime/task_types.h` — C++ structs for Task Definition schema
- `firmware/main/runtime/task_runtime.h` — public API
- `firmware/main/runtime/task_runtime.cpp` — full engine: parse, deploy, persist, safe state
- `firmware/main/mcp/mcp_tools.cpp` — 5 new tools added: task_deploy, task_list, task_pause, task_resume, task_delete

### Architecture
- Each deployed task → FreeRTOS task on Core 1, priority 5
- Setup phase (gpio_configure, pwm_configure): runs once on task start
- Loop phase (gpio_write, pwm_set_duty): runs every 100ms
- Source reads (adc_periodic, gpio_read): run at configured interval_ms
- NVS slots tj0–tj7: JSON strings persisted per task
- WiFi disconnect >5s → safe_state_on_disconnect executes, loop halts
- WiFi reconnect → setup re-runs, loop resumes

### Verified
- Deploy task → task_list shows RUNNING ✓
- pause/resume → status changes correctly ✓
- Disconnect Python → task keeps running independently ✓
- Power cycle ESP32 → task restarts automatically within 3s ✓  (NVS confirmed)
- task_delete → safe state executed, task killed, NVS erased, list empty ✓

---

## Phase 4 — Manifest Engine ✅ COMPLETE

**Date:** 2026-06-02

### What was built
Live device state document built from HAL registries + task runtime.

### Files created/modified
- `hal_gpio.h/cpp` — `GpioPinState[40]`, updated on every configure/write, `hal_gpio_get_state()`
- `hal_pwm.h/cpp` — `PwmChannelState` exposed in header with pin/freq/duty_percent, `hal_pwm_get_state()`
- `hal_adc.h/cpp` — `AdcChannelState` exposed in header with attenuation + cali_valid, `hal_adc_get_state()`
- `runtime/task_runtime.h/cpp` — `TaskInfo` struct + `task_runtime_get_list()` + `start_tick` for uptime
- `manifest/manifest_engine.h/cpp` — assembles live JSON from all HAL read-backs + task list
- `mcp/mcp_tools.cpp` — `tool_manifest_get` now delegates to `manifest_engine_build()`

### Verified output
```
device:  physagent-ac1878  heap=190480
wifi:    iot1
gpio:    [{'pin': 2, 'mode': 'OUTPUT', 'pull': 'NONE', 'level': 1}]
pwm:     [{'channel': 0, 'pin': 25, 'freq_hz': 20000, 'duty_percent': 60}]
adc:     [{'channel': 0, 'attenuation': '11dB (0-3.9V)', 'calibrated': True}]
tools:   13 tools listed
```

---

## Phase 5 — AI Agent ✅ COMPLETE

**Date:** 2026-06-02

### What was built
Python agent connecting natural language to ESP32 hardware via Groq (Llama 3.3 70B).

### Files created
- `agent/agent.py` — full agentic loop: manifest seed → tool call → ESP32 → result → reply
- `agent/mcp_client.py` — WebSocket MCP client wrapper
- `agent/prompts.py` — system prompt + tool schema builder

### Verified
- `read the manifest` → described live hardware state correctly ✓
- `turn off onboard led` → called gpio_write(pin=2, level=0), LED turned off ✓
- `I2C sensor connected` → correctly reported I2C not available (not in tool list) ✓
- Full tool-call loop working: Groq reasons → calls tools → gets results → reports back ✓

### Stack
- LLM: Llama 3.3 70B via Groq API (free tier, 14,400 req/day)
- WebSocket: direct to ESP32 at ws://10.117.137.33:8765/ws
- Tool format: OpenAI-compatible function calling

---

## Up Next

### Phase 6 — Dashboard PoC
- WebSocket JSON-RPC 2.0 server on port 8765
- Tools: gpio_configure, gpio_write, gpio_read, pwm_configure, pwm_set_duty, pwm_stop, adc_read, manifest_get
- FreeRTOS task structure: Core 0 (wifi + mcp_server), Core 1 (hal_executor + watchdog)
- command_queue + response_queue (depth 16)

### Phase 3 — Task Runtime
### Phase 4 — Manifest Engine
### Phase 5 — AI Agent (Python + Claude API)
### Phase 6 — Dashboard PoC
