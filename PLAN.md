# PhysAgent Core — Proof of Concept Execution Plan

**Goal:** Prove that an ESP32 running PhysAgent Core firmware can be fully
configured and controlled by an AI agent using natural language, with zero
device-specific code written by the user.

**Milestone that proves the concept:**
A user types "motor driver connected to D23, D24, D25. Make it run forward at
60% speed" into a terminal prompt. The AI agent configures the pins, sets the
PWM, and the motor runs — without any firmware reflash or manual coding.

---

## Tools and environment

### What you need installed

- **ESP-IDF v5.2+** — the official Espressif development framework.
  Do NOT use Arduino. All firmware is pure ESP-IDF C++.
  Install guide: https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/

- **Python 3.11+** — for the MCP host agent and test scripts.

- **pip packages** — `websockets`, `anthropic`, `asyncio`, `json`, `rich`
  (rich is for nice terminal output during testing).

- **VS Code + ESP-IDF extension** — optional but makes flashing and monitoring
  much easier. Or use `idf.py` commands directly from terminal.

- **Your ESP32 board** — any ESP32 (not S2/S3/C3 for now, plain ESP32 first).
  A breadboard, one L298N or L293D motor driver module, one small DC motor,
  three jumper wires for D23/D24/D25.

### Repository structure to create

```
physagent-core/
├── firmware/                  ← ESP-IDF project
│   ├── CMakeLists.txt
│   ├── sdkconfig.defaults
│   └── main/
│       ├── CMakeLists.txt
│       ├── main.cpp           ← app_main, core task setup
│       ├── hal/
│       │   ├── hal_gpio.h / .cpp
│       │   ├── hal_pwm.h  / .cpp
│       │   ├── hal_adc.h  / .cpp
│       │   └── hal_i2c.h  / .cpp
│       ├── mcp/
│       │   ├── mcp_server.h / .cpp    ← WebSocket JSON-RPC server
│       │   └── mcp_tools.h  / .cpp   ← tool registry + handlers
│       ├── runtime/
│       │   ├── task_runtime.h / .cpp  ← task definition interpreter
│       │   └── task_types.h           ← structs for task definitions
│       ├── manifest/
│       │   └── manifest_engine.h / .cpp
│       └── safety/
│           └── safety_core.h / .cpp
├── agent/                     ← Python AI agent
│   ├── agent.py               ← main agent loop
│   ├── mcp_client.py          ← WebSocket MCP client
│   ├── tools.py               ← tool call formatter
│   └── prompts.py             ← system prompt for the agent
├── tests/
│   ├── test_hal.py            ← direct tool call tests (no AI)
│   └── test_agent.py          ← full NL→hardware tests
└── docs/
    ├── task-definition-schema.md
    └── tool-reference.md
```

---

## Phase 0 — Environment and board verification

**Time estimate: 1 day**

**What you do:**

1. Install ESP-IDF and verify `idf.py --version` runs cleanly.
2. Create the repo structure above (empty files, correct CMakeLists.txt).
3. Flash a "Hello World" IDF project to confirm your toolchain works.
4. Flash the IDF `wifi_station` example and confirm your board connects to WiFi.
   This confirms your board's WiFi hardware is functional.
5. Flash the IDF `websocket_server` example and confirm you can connect
   to it from a Python `websockets` client on your laptop.

**Done when:** Python script on laptop sends "ping" over WebSocket to ESP32
and gets "pong" back.

**Why this matters:** Every layer above depends on WiFi + WebSocket working
reliably. Do not skip this verification.

---

## Phase 1 — Hardware Abstraction Layer (HAL)

**Time estimate: 5–7 days**

**What you build:**

A clean C++ HAL layer wrapping ESP-IDF drivers. Four modules, each with a
header and implementation file.

### hal_gpio

```
Functions to implement:
- hal_gpio_configure(pin, mode, pull)
    mode: INPUT | OUTPUT | INPUT_OUTPUT
    pull: PULL_NONE | PULL_UP | PULL_DOWN
- hal_gpio_write(pin, level)
- hal_gpio_read(pin) → int
- hal_gpio_set_interrupt(pin, edge, callback_fn)
    edge: RISING | FALLING | BOTH
```

Key requirement: interrupt callback must use `gpio_isr_handler_add` and post
to a FreeRTOS queue — never do work inside the ISR itself.

### hal_pwm

```
Functions to implement:
- hal_pwm_configure(channel, pin, freq_hz, resolution_bits)
    Use LEDC peripheral. Resolution 10–13 bits depending on freq.
    For motor control: 20000 Hz, 10-bit resolution.
- hal_pwm_set_duty(channel, duty_percent)
    duty_percent: 0.0–100.0
- hal_pwm_stop(channel)
```

Key requirement: frequency and resolution must be explicitly configurable.
Never hardcode 490Hz (that's Arduino garbage). Default motor frequency: 20kHz.

### hal_adc

```
Functions to implement:
- hal_adc_configure(channel, attenuation)
    attenuation: 0dB (0–1.1V) | 6dB (0–2.2V) | 11dB (0–3.9V)
- hal_adc_read_mv(channel) → int   (returns millivolts, not raw counts)
- hal_adc_read_raw(channel) → int
```

Key requirement: apply ESP32 ADC calibration using `esp_adc_cal_characterize`.
Raw ADC on ESP32 has ±10% error without calibration. With calibration ±5%.

### hal_i2c

```
Functions to implement:
- hal_i2c_init(port, sda_pin, scl_pin, freq_hz)
- hal_i2c_scan() → list of found addresses (for manifest engine)
- hal_i2c_write(address, reg, data, len)
- hal_i2c_read(address, reg, buf, len) → esp_err_t
```

**Test each module** using `test_hal.py` — a Python script that connects via
WebSocket MCP and calls raw HAL tools to verify each function works.

**Done when:**
- `gpio_write(23, 1)` turns on an LED.
- `pwm_set(channel=0, pin=25, freq=20000, duty=50.0)` runs motor at 50%.
- `adc_read_mv(channel=0)` returns sensible millivolt values.
- `i2c_scan()` finds your I2C sensor on the bus.

---

## Phase 2 — MCP Server (minimal, 8 core tools)

**Time estimate: 4–5 days**

**What you build:**

A WebSocket server running on port 8765 that speaks JSON-RPC 2.0 (the
protocol underneath MCP). It needs to handle these message types:

```
initialize          → handshake, return server info and protocol version
tools/list          → return manifest of all available tools with schemas
tools/call          → execute a tool and return result
notifications/subscribe  → client wants to receive hardware state changes
```

**The 8 tools for phase 2 (everything else comes later):**

```
1.  gpio_configure(pin, mode, pull)
2.  gpio_write(pin, level)
3.  gpio_read(pin)  → returns {pin, level, timestamp}
4.  pwm_configure(channel, pin, freq_hz, resolution_bits)
5.  pwm_set_duty(channel, duty_percent)
6.  pwm_stop(channel)
7.  adc_read(channel, attenuation)  → returns {channel, millivolts, raw}
8.  manifest_get()  → returns full device capability document
```

**JSON-RPC request format (what the agent sends):**

```json
{
  "jsonrpc": "2.0",
  "id": 1,
  "method": "tools/call",
  "params": {
    "name": "gpio_write",
    "arguments": { "pin": 23, "level": 1 }
  }
}
```

**JSON-RPC response format (what the ESP32 returns):**

```json
{
  "jsonrpc": "2.0",
  "id": 1,
  "result": {
    "success": true,
    "pin": 23,
    "level": 1,
    "timestamp_ms": 45230
  }
}
```

**FreeRTOS task structure at this point:**

```
Core 0:
  - wifi_task (priority 5) — maintains WiFi connection, reconnects on drop
  - mcp_server_task (priority 4) — WebSocket server, receives RPC calls,
                                    queues them to command_queue

Core 1:
  - hal_executor_task (priority 6) — reads from command_queue, calls HAL,
                                      posts result to response_queue
  - watchdog_task (priority 7) — highest priority, monitors connection state,
                                  goes to safe state if connection lost >5s

Shared:
  - command_queue (xQueueCreate, depth 16)
  - response_queue (xQueueCreate, depth 16)
  - event_queue (for hardware state changes, depth 32)
```

**Done when:** Python script can call all 8 tools and get correct responses.
Test script `tests/test_hal.py` runs all 8 calls and prints PASS/FAIL per tool.

---

## Phase 3 — Task Runtime (the core innovation)

**Time estimate: 8–10 days**

**What you build:**

The Task Runtime is an interpreter that takes a Task Definition JSON document,
instantiates it as a FreeRTOS task, and runs it forever — independent of
network. This is the thing that makes "series of tasks" work on-device.

### Task Definition schema (design this first)

```json
{
  "task_id": "motor_speed_control",
  "version": 1,
  "description": "Run motor forward at 60%",
  "sources": [
    {
      "id": "src_adc",
      "type": "adc_periodic",
      "channel": 0,
      "attenuation": "11db",
      "interval_ms": 100
    }
  ],
  "actions": [
    {
      "id": "act_pwm",
      "type": "pwm_set_duty",
      "channel": 0,
      "duty_percent": 60.0
    },
    {
      "id": "act_dir_fwd",
      "type": "gpio_write",
      "pin": 23,
      "level": 1
    },
    {
      "id": "act_dir_rev",
      "type": "gpio_write",
      "pin": 24,
      "level": 0
    }
  ],
  "conditions": [],
  "state_machine": null,
  "safety": {
    "max_pwm_duty": 90.0,
    "safe_state_on_disconnect": [
      { "type": "pwm_set_duty", "channel": 0, "duty_percent": 0.0 },
      { "type": "gpio_write", "pin": 23, "level": 0 },
      { "type": "gpio_write", "pin": 24, "level": 0 }
    ]
  }
}
```

### Task Runtime adds 5 new MCP tools

```
9.  task_deploy(task_definition_json)  → deploys task, starts FreeRTOS task
10. task_list()  → returns all running task IDs and status
11. task_pause(task_id)
12. task_resume(task_id)
13. task_delete(task_id)
14. task_update_params(task_id, params_json)  → live parameter update
```

### Execution model inside the runtime

Each deployed task runs as a FreeRTOS task on Core 1 with this loop:

```
while (true) {
    1. Execute all sources (read ADC, read GPIO, read I2C, etc.)
       Store results in task-local state map.

    2. Evaluate all conditions against current state.
       (if voltage > 2.0V → flag set)

    3. Execute triggered actions.
       (set PWM duty, write GPIO, etc.)

    4. Check state machine transitions.
       (if condition X → move to state Y, run entry actions)

    5. vTaskDelay for the task's configured tick interval.
}
```

### Persistence

Deployed tasks are written to NVS (non-volatile storage) flash.
On reboot, the runtime reads all stored tasks and restarts them automatically.
This is critical — power cycle should restore full operation without re-connecting
to the agent.

**Done when:**
- Deploy the motor task JSON via Python script (not the AI agent yet).
- Motor runs at 60% duty cycle forward.
- Kill the Python script (disconnect). Motor keeps running.
- Power cycle the ESP32. Motor restarts automatically within 3 seconds of boot.
- Call `task_update_params` to change duty to 30%. Motor slows down live.
- Call `task_delete`. Motor stops. Pins go to safe state.

---

## Phase 4 — Manifest Engine

**Time estimate: 2–3 days**

**What you build:**

On boot, the ESP32 generates a complete JSON document describing itself.
This is what the AI agent reads to understand what hardware it can control.

```json
{
  "device": {
    "id": "physagent-a4f2b3",
    "firmware_version": "0.1.0",
    "chip": "ESP32",
    "free_heap_bytes": 180432,
    "uptime_seconds": 45
  },
  "capabilities": {
    "gpio_pins": [0,1,2,3,4,5,12,13,14,15,16,17,18,19,21,22,23,24,25,26,27,32,33,34,35,36,39],
    "adc_channels": [0,1,2,3,4,5,6,7],
    "pwm_channels": 16,
    "i2c_ports": 2,
    "spi_ports": 3,
    "uart_ports": 3
  },
  "configured_pins": [
    { "pin": 23, "mode": "OUTPUT", "label": "motor_dir_a", "current_level": 1 },
    { "pin": 24, "mode": "OUTPUT", "label": "motor_dir_b", "current_level": 0 },
    { "pin": 25, "mode": "PWM",    "label": "motor_speed",  "pwm_channel": 0,
      "freq_hz": 20000, "current_duty_percent": 60.0 }
  ],
  "i2c_devices": [
    { "address": "0x48", "port": 0, "detected": true }
  ],
  "running_tasks": [
    { "task_id": "motor_speed_control", "status": "RUNNING", "uptime_seconds": 120 }
  ],
  "tools": [
    {
      "name": "gpio_write",
      "description": "Set a GPIO pin high or low",
      "inputSchema": {
        "type": "object",
        "properties": {
          "pin":   { "type": "integer", "description": "GPIO pin number" },
          "level": { "type": "integer", "enum": [0, 1] }
        },
        "required": ["pin", "level"]
      }
    }
    // ... all 14 tools
  ]
}
```

**Done when:** `manifest_get()` returns the above document accurately reflecting
current device state. When you configure a pin, the manifest updates immediately.

---

## Phase 5 — AI Agent integration

**Time estimate: 3–4 days**

**What you build:**

A Python agent that connects to the ESP32 MCP server, fetches the manifest,
and takes natural language instructions to control the hardware.

### agent.py structure

```python
import asyncio
import anthropic
from mcp_client import MCPClient

async def main():
    # 1. Connect to ESP32
    client = MCPClient("ws://192.168.1.x:8765")
    await client.connect()

    # 2. Fetch manifest
    manifest = await client.call_tool("manifest_get", {})

    # 3. Build system prompt
    system_prompt = build_system_prompt(manifest)

    # 4. Conversation loop
    claude = anthropic.Anthropic()
    messages = []

    while True:
        user_input = input("\nYou: ")
        messages.append({"role": "user", "content": user_input})

        response = claude.messages.create(
            model="claude-sonnet-4-6",
            max_tokens=4096,
            system=system_prompt,
            tools=manifest_to_claude_tools(manifest),
            messages=messages
        )

        # Handle tool calls from Claude
        while response.stop_reason == "tool_use":
            tool_results = []
            for block in response.content:
                if block.type == "tool_use":
                    print(f"  → Calling {block.name}({block.input})")
                    result = await client.call_tool(block.name, block.input)
                    print(f"  ← {result}")
                    tool_results.append({
                        "type": "tool_result",
                        "tool_use_id": block.id,
                        "content": str(result)
                    })

            messages.append({"role": "assistant", "content": response.content})
            messages.append({"role": "user", "content": tool_results})

            response = claude.messages.create(
                model="claude-sonnet-4-6",
                max_tokens=4096,
                system=system_prompt,
                tools=manifest_to_claude_tools(manifest),
                messages=messages
            )

        messages.append({"role": "assistant",
                          "content": response.content[0].text})
        print(f"\nAgent: {response.content[0].text}")
```

### System prompt for the agent (prompts.py)

```
You are PhysAgent — an AI that controls physical hardware on an ESP32
microcontroller via MCP tool calls.

You have direct control of the following hardware:
{manifest_json}

Rules you must follow:
1. Before calling any tool, confirm you understand which physical pins
   are involved and what effect the call will have.
2. For motor drivers, always set direction pins before setting PWM duty.
3. Never set PWM duty above 90% unless the user explicitly confirms.
4. When deploying a task, always include a safe_state_on_disconnect
   that stops all actuators.
5. After completing a hardware action, report what you did and the
   current state of affected pins.
6. If the user asks for something that requires hardware you don't have
   (e.g., I2C sensor not detected on bus), say so clearly.

When a user describes a connection (e.g., "motor driver on D23, D24, D25"),
your first step is always to call gpio_configure and pwm_configure
to set up those pins correctly before any other action.
```

**Done when:**

These exact inputs produce the correct hardware behavior:

```
"motor driver connected to D23, D24, PWM on D25. run forward at 60%"
→ gpio_configure(23, OUTPUT), gpio_configure(24, OUTPUT),
  pwm_configure(0, 25, 20000, 10),
  gpio_write(23, 1), gpio_write(24, 0), pwm_set_duty(0, 60.0)
→ Motor runs forward at 60%

"slow it down to 30%"
→ pwm_set_duty(0, 30.0)
→ Motor slows down

"stop the motor"
→ pwm_set_duty(0, 0.0), gpio_write(23, 0), gpio_write(24, 0)
→ Motor stops

"make it run automatically — if the voltage on ADC0 goes above 2V,
 run at 70%, below 1.5V stop it"
→ task_deploy({ hysteresis task definition })
→ Disconnect Python. Motor still responds to ADC voltage autonomously.
```

---

## Phase 6 — Dashboard proof of concept

**Time estimate: 3–4 days**

**What you build:**

A minimal web dashboard (single HTML file, no framework) that:
1. Connects to ESP32 WebSocket directly.
2. Fetches manifest and renders controls dynamically.
3. Motor speed slider → calls `pwm_set_duty`.
4. Direction toggle → calls `gpio_write` on direction pins.
5. Live ADC voltage readout updating every 500ms.

This proves the "non-technical user" experience. The dashboard code has
zero knowledge of motor drivers. It reads the manifest and renders
appropriate controls based on pin configuration.

The AI agent adds one new tool for this phase: `dashboard_generate()` which
returns a Dashboard Definition JSON describing what controls to render and
which tools they map to. The web client reads this JSON and renders accordingly.

**Done when:**
User opens `dashboard.html` in browser, connects to ESP32, sees motor controls
and ADC readout — without having written a single line of device-specific code.

---

## What to use: Claude Code vs manual copy-paste

**Use Claude Code. Strongly.**

Here is the exact reason: the firmware has ~12 interdependent files. When
you change the HAL interface in `hal_gpio.h`, the same change needs to
propagate to `mcp_tools.cpp`, the manifest schema in `manifest_engine.cpp`,
and the tool definitions in `agent/tools.py`. Claude Code can see and edit
all of these simultaneously in one session, understands the build errors from
`idf.py build`, and can fix them across files without you manually tracking
what changed where.

Manual copy-paste works for single files. It breaks down the moment you have
a compile error that spans three files — you'd have to paste each file back,
describe the error, get a fix, paste again. That loop is painful for a codebase
this size.

### How to use Claude Code for this project

```bash
# Install Claude Code
npm install -g @anthropic-ai/claude-code

# Navigate to your project root
cd physagent-core

# Start a session
claude

# First session: set up the project structure and Phase 0
> "Build the ESP-IDF project skeleton for PhysAgent Core.
   Create the directory structure from the plan, write CMakeLists.txt
   for the main component, and create a minimal main.cpp that starts
   a WiFi connection and logs the IP address. Use ESP-IDF v5.2 API."

# Second session: Phase 1 HAL
> "Implement hal_gpio.h and hal_gpio.cpp. Requirements:
   non-blocking, thread-safe, interrupt via FreeRTOS queue, not ISR direct."
```

Give Claude Code one phase at a time. Don't dump the entire plan into one
prompt — the context gets too large and the output quality drops. Each session
should produce one module that you can verify with `idf.py build` before moving on.

### The workflow loop

```
1. Open Claude Code in physagent-core/
2. Say "implement [module] per the plan"
3. Claude writes the files
4. You run: idf.py build
5. If errors: paste them into Claude Code, it fixes across all affected files
6. Flash: idf.py -p /dev/ttyUSB0 flash monitor
7. Run test_hal.py, verify PASS
8. Move to next module
```

This loop takes 20–40 minutes per module when it's going well.

---

## Timeline summary

| Phase | What | Days |
|-------|------|------|
| 0 | Environment + WiFi + WebSocket verification | 1 |
| 1 | HAL — GPIO, PWM, ADC, I2C | 5–7 |
| 2 | MCP server — 8 core tools | 4–5 |
| 3 | Task Runtime — deploy/run/persist | 8–10 |
| 4 | Manifest Engine | 2–3 |
| 5 | AI Agent — Python + Claude API | 3–4 |
| 6 | Dashboard PoC | 3–4 |
| **Total** | | **26–34 days** |

That is roughly **6–8 weeks of solid work** building one module per day
or every other day alongside your coursework. The first 3 phases are the
hardest and most important. Once Phase 3 is working you have something
genuinely worth patenting and showing to people.

---

## First thing to do right now

1. Install ESP-IDF if not already installed.
2. Create the `physagent-core/` directory.
3. Open Claude Code inside it.
4. Say this:

```
"Create an ESP-IDF v5.2 project called physagent-core.
 Directory structure:
   main/main.cpp
   main/CMakeLists.txt
   CMakeLists.txt
   sdkconfig.defaults

 main.cpp should:
 - Connect to WiFi using credentials from sdkconfig (EXAMPLE_WIFI_SSID, EXAMPLE_WIFI_PASS)
 - Log the assigned IP address
 - Start a minimal WebSocket server on port 8765 using esp_websocket_server
 - On any incoming message, echo it back with prefix 'ECHO: '
 - Run the WiFi and WebSocket tasks on separate FreeRTOS tasks pinned to Core 0

 Use ESP-IDF v5.2 APIs only. No Arduino."
```

That is Phase 0. Verify it, flash it, connect from Python with
`websockets`, send "ping", get "ECHO: ping" back. Then start Phase 1.

---

*Document version 0.1 — PhysAgent Core PoC Plan*
*Author: Vedant (23BIT209, PDEU)*
