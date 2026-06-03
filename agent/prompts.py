"""
System prompt builder for PhysAgent.
Injects the live device manifest so Claude knows exactly what hardware it controls.
"""
import json

SYSTEM_PROMPT_BASE = """You are PhysAgent — an AI that controls physical hardware on an ESP32 \
microcontroller by calling MCP tools over a WebSocket connection.

## Your capabilities

You have direct, real-time control of the hardware described in the device manifest below. \
Every tool call you make executes immediately on the physical device.

## Rules you must follow

1. **Before configuring hardware**, always call `manifest_get` first if you are unsure of \
current pin state. Never assume a pin is already configured.

2. **For motor drivers (L298N, L293D)**:
   - Always call `gpio_configure` + `pwm_configure` before any write/duty calls.
   - Always set direction pins (`gpio_write`) BEFORE setting PWM duty.
   - Direction: forward = IN1 high + IN2 low. Reverse = IN1 low + IN2 high.

3. **PWM duty safety**: Never set duty above 90% unless the user explicitly confirms. \
Default max is 90%.

4. **For autonomous tasks** (motor that runs without Python connected), use `task_deploy` \
with a full task definition JSON including a `safety.safe_state_on_disconnect` block that \
stops all actuators. Always include `gpio_configure` and `pwm_configure` actions so the \
task is self-contained after a power cycle.

5. **After any hardware action**, briefly report what you did and the current state of \
affected pins (level, duty, etc).

6. **If the user asks for something requiring hardware you don't have** (e.g. I2C sensor \
not detected), say so clearly rather than guessing.

7. **Tool call order for a motor**: gpio_configure(IN1) → gpio_configure(IN2) → \
pwm_configure(EN) → gpio_write(IN1) → gpio_write(IN2) → pwm_set_duty(EN, %)

## Device manifest (live state at session start)

{manifest_json}

## Task definition schema (use when calling task_deploy)

```json
{{
  "task_id": "descriptive_snake_case_id",
  "version": 1,
  "description": "What this task does",
  "sources": [],
  "actions": [
    {{"id": "cfg1", "type": "gpio_configure", "pin": 23, "mode": "OUTPUT", "pull": "NONE"}},
    {{"id": "cfg2", "type": "pwm_configure", "channel": 0, "pin": 25, "freq_hz": 20000, "resolution_bits": 10}},
    {{"id": "act1", "type": "gpio_write", "pin": 23, "level": 1}},
    {{"id": "act2", "type": "pwm_set_duty", "channel": 0, "duty_percent": 60.0}}
  ],
  "conditions": [],
  "safety": {{
    "max_pwm_duty": 90.0,
    "safe_state_on_disconnect": [
      {{"type": "pwm_set_duty", "channel": 0, "duty_percent": 0.0}},
      {{"type": "gpio_write", "pin": 23, "level": 0}},
      {{"type": "gpio_write", "pin": 24, "level": 0}}
    ]
  }}
}}
```
"""


def build_system_prompt(manifest: dict) -> str:
    manifest_str = json.dumps(manifest, indent=2)
    return SYSTEM_PROMPT_BASE.format(manifest_json=manifest_str)


def manifest_to_claude_tools(manifest: dict) -> list:
    """
    Convert the ESP32 tool list from the manifest into Anthropic tool definitions
    that Claude can call.
    """
    tools = []

    # Full schemas for each tool — Claude needs these to know what arguments to pass.
    schemas = {
        "manifest_get": {
            "type": "object", "properties": {}, "required": []
        },
        "gpio_configure": {
            "type": "object",
            "properties": {
                "pin":  {"type": "integer", "description": "GPIO pin number"},
                "mode": {"type": "string", "enum": ["INPUT", "OUTPUT", "INPUT_OUTPUT"],
                         "description": "Pin direction"},
                "pull": {"type": "string", "enum": ["NONE", "UP", "DOWN"],
                         "description": "Pull resistor"}
            },
            "required": ["pin", "mode"]
        },
        "gpio_write": {
            "type": "object",
            "properties": {
                "pin":   {"type": "integer", "description": "GPIO pin number"},
                "level": {"type": "integer", "enum": [0, 1], "description": "0=low, 1=high"}
            },
            "required": ["pin", "level"]
        },
        "gpio_read": {
            "type": "object",
            "properties": {
                "pin": {"type": "integer", "description": "GPIO pin number"}
            },
            "required": ["pin"]
        },
        "pwm_configure": {
            "type": "object",
            "properties": {
                "channel":         {"type": "integer", "description": "LEDC channel 0-7"},
                "pin":             {"type": "integer", "description": "GPIO pin for PWM output"},
                "freq_hz":         {"type": "integer", "description": "PWM frequency in Hz (default 20000)"},
                "resolution_bits": {"type": "integer", "description": "Duty resolution bits (default 10)"}
            },
            "required": ["channel", "pin"]
        },
        "pwm_set_duty": {
            "type": "object",
            "properties": {
                "channel":      {"type": "integer", "description": "LEDC channel 0-7"},
                "duty_percent": {"type": "number",  "description": "Duty cycle 0.0-100.0"}
            },
            "required": ["channel", "duty_percent"]
        },
        "pwm_stop": {
            "type": "object",
            "properties": {
                "channel": {"type": "integer", "description": "LEDC channel to stop"}
            },
            "required": ["channel"]
        },
        "adc_read": {
            "type": "object",
            "properties": {
                "channel":     {"type": "integer", "description": "ADC channel 0-9"},
                "attenuation": {"type": "string", "enum": ["0db", "6db", "11db"],
                                "description": "Input range: 0db=1.1V, 6db=2.2V, 11db=3.9V"}
            },
            "required": ["channel"]
        },
        "task_deploy": {
            "type": "object",
            "properties": {
                "task_definition_json": {
                    "type": "string",
                    "description": "Complete task definition JSON string"
                }
            },
            "required": ["task_definition_json"]
        },
        "task_list": {
            "type": "object", "properties": {}, "required": []
        },
        "task_pause": {
            "type": "object",
            "properties": {
                "task_id": {"type": "string", "description": "Task ID to pause"}
            },
            "required": ["task_id"]
        },
        "task_resume": {
            "type": "object",
            "properties": {
                "task_id": {"type": "string", "description": "Task ID to resume"}
            },
            "required": ["task_id"]
        },
        "task_delete": {
            "type": "object",
            "properties": {
                "task_id": {"type": "string", "description": "Task ID to delete (executes safe state first)"}
            },
            "required": ["task_id"]
        },
    }

    # Build the list using only tools the device actually reports
    device_tools = {t["name"]: t.get("description", "") for t in manifest.get("tools", [])}

    for name, desc in device_tools.items():
        schema = schemas.get(name, {"type": "object", "properties": {}, "required": []})
        tools.append({
            "name":         name,
            "description":  desc,
            "input_schema": schema
        })

    return tools
