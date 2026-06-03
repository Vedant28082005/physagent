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

## Phase 6 — Dashboard PoC ✅ COMPLETE

**Date:** 2026-06-03

### What was built
A single self-contained `dashboard.html` (~670 lines, vanilla JS, no framework,
no build step) that talks directly to the ESP32 MCP WebSocket and renders
controls dynamically from the live manifest.

### Sections
- **Device** — id, chip, IDF version, WiFi SSID + RSSI, heap, uptime
- **I2C Sensors** — AHT21 temp/humidity + ENS160 AQI/TVOC/eCO2 polled every 3s
- **ADC** — bar + millivolt readout, refreshed every 500ms (the PLAN.md
  requirement for live voltage)
- **GPIO** — toggles for every configured OUTPUT pin
- **PWM** — sliders showing freq/resolution, capped at 90%
- **Motor preset** — auto-shows when ≥2 OUTPUT pins + ≥1 PWM channel exist;
  direction toggle + speed slider + Stop button (matches PLAN.md Phase 6
  requirement)
- **Running Tasks** — pause / resume / delete buttons per task
- **Quick Deploy — Blink** — pin / on_ms / off_ms inputs, deploys asymmetric
  toggle task
- **Activity log** — last 80 RPC results, ok/err colour-coded

### Design notes
- Zero framework, zero build, single file — open in any browser
- Mobile responsive (CSS grid, safe-area-insets, viewport-fit=cover)
- WebSocket address persisted in localStorage
- 8 s RPC timeout, auto-cleanup on socket close
- Dashboard reads device manifest and renders appropriate controls based on
  what pins are configured — matches PLAN.md's "non-technical user" goal
  (the dashboard code has zero knowledge of motor drivers)

### I2C sensor driver registry (added in follow-up)
First pass hardcoded AHT21 + ENS160 sequences inline. Refactored into a
`SENSOR_DRIVERS` object keyed by I2C address. Each entry has an optional
`init(rpc)` that runs once per session and a `read(rpc)` that returns
`[{label, value, unit}]`. The polling loop is now fully generic:
iterate detected addresses → look up driver → run plan → render stats.

Bundled drivers:
  - 0x38  AHT21    (temperature, humidity)
  - 0x53  ENS160   (AQI, TVOC, eCO2)
  - 0x76  BME280   (raw pres/temp/hum — coefficients not implemented)
  - 0x68  MPU6050  (3-axis accel, gyro, temperature)
  - 0x23  BH1750   (lux)

Adding a new sensor = adding one object literal. Unknown addresses are still
listed in the header but no readings shown; the empty state suggests adding
a driver.

### Verified
- Open in browser → Connect → live manifest fetched
- GPIO toggle clicks call `gpio_write`, ESP32 LED reacts
- PWM slider changes call `pwm_set_duty` on release
- ADC channel updates every 500ms
- AHT21 + ENS160 readouts refresh every 3s
- Task pause/resume/delete buttons fire correct MCP tools
- Motor section appears automatically once direction pins + PWM are configured
- Deploys asymmetric blink tasks identical to the agent

---

## All phases complete

Phase 0–6 done and verified. Ready for whatever's next (voice input, more
sensor drivers, OTA updates, a real React dashboard, multi-device, etc.)
