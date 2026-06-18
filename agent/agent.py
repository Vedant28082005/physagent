"""
PhysAgent — natural language → ESP32 hardware control.
Runs Llama 3 8B locally via Ollama (CUDA on supported GPUs).

Cross-platform:
    Windows : python agent.py     (or  py -3 agent.py)
    macOS   : python3 agent.py
    Linux   : python3 agent.py

Optional environment overrides:
    PHYSAGENT_ESP32_URI    default ws://10.117.137.33:8765/ws
    PHYSAGENT_OLLAMA_BASE  default http://localhost:11434/v1
    PHYSAGENT_OLLAMA_MODEL default llama3-groq-tool-use:8b
    PHYSAGENT_WORKSPACE    default ~/PhysAgent/workspace
"""
import asyncio
import json
import os
import re
import sys
from pathlib import Path

import websockets
from openai import OpenAI

# ── Config (env-overridable for cross-machine use) ────────────────────────────

ESP32_URI    = os.environ.get("PHYSAGENT_ESP32_URI",
                              "ws://10.117.137.33:8765/ws")
OLLAMA_MODEL = os.environ.get("PHYSAGENT_OLLAMA_MODEL",
                              "llama3-groq-tool-use:8b")
OLLAMA_BASE  = os.environ.get("PHYSAGENT_OLLAMA_BASE",
                              "http://localhost:11434/v1")

# Workspace is resolved via pathlib.Path.home() so it works on Win/Mac/Linux
WORKSPACE_DIR = Path(os.environ.get("PHYSAGENT_WORKSPACE",
                                     str(Path.home() / "PhysAgent" / "workspace")))

# Session state for context-aware commands ("now every 3 sec")
_STATE = {}

# ── Tool definitions (OpenAI/Groq format) ─────────────────────────────────────

TOOLS = [
    {
        "type": "function",
        "function": {
            "name": "manifest_get",
            "description": (
                "Returns live device state: configured GPIO pins, PWM channels, "
                "ADC channels, running tasks, WiFi info, heap. "
                "Call this first to understand current hardware state."
            ),
            "parameters": {"type": "object", "properties": {}, "required": []}
        }
    },
    {
        "type": "function",
        "function": {
            "name": "gpio_configure",
            "description": "Configure a GPIO pin as INPUT or OUTPUT with optional pull resistor.",
            "parameters": {
                "type": "object",
                "properties": {
                    "pin":  {"type": "integer", "description": "GPIO pin number"},
                    "mode": {"type": "string",  "enum": ["INPUT", "OUTPUT", "INPUT_OUTPUT"],
                             "description": "Pin direction"},
                    "pull": {"type": "string",  "enum": ["NONE", "UP", "DOWN"],
                             "description": "Pull resistor"}
                },
                "required": ["pin", "mode", "pull"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "gpio_write",
            "description": "Set a GPIO output pin HIGH (1) or LOW (0).",
            "parameters": {
                "type": "object",
                "properties": {
                    "pin":   {"type": "integer", "description": "GPIO pin number"},
                    "level": {"type": "integer", "description": "0=LOW  1=HIGH"}
                },
                "required": ["pin", "level"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "gpio_read",
            "description": "Read the current level of a GPIO pin.",
            "parameters": {
                "type": "object",
                "properties": {
                    "pin": {"type": "integer", "description": "GPIO pin number"}
                },
                "required": ["pin"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "pwm_configure",
            "description": (
                "Configure a LEDC PWM channel on a GPIO pin. "
                "For motor control use freq_hz=20000, resolution_bits=10."
            ),
            "parameters": {
                "type": "object",
                "properties": {
                    "channel":         {"type": "integer", "description": "LEDC channel 0-7"},
                    "pin":             {"type": "integer", "description": "GPIO pin for PWM output"},
                    "freq_hz":         {"type": "integer", "description": "Frequency Hz (default 20000)"},
                    "resolution_bits": {"type": "integer", "description": "Duty resolution bits (default 10)"}
                },
                "required": ["channel", "pin", "freq_hz", "resolution_bits"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "pwm_set_duty",
            "description": "Set PWM duty cycle as a percentage 0.0-100.0.",
            "parameters": {
                "type": "object",
                "properties": {
                    "channel":      {"type": "integer", "description": "LEDC channel 0-7"},
                    "duty_percent": {"type": "number",  "description": "Duty cycle 0.0-100.0"}
                },
                "required": ["channel", "duty_percent"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "pwm_stop",
            "description": "Stop PWM on a channel (sets duty to 0).",
            "parameters": {
                "type": "object",
                "properties": {
                    "channel": {"type": "integer", "description": "LEDC channel 0-7"}
                },
                "required": ["channel"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "adc_read",
            "description": "Read ADC channel. Returns calibrated millivolts and raw count.",
            "parameters": {
                "type": "object",
                "properties": {
                    "channel":     {"type": "integer", "description": "ADC channel 0-9"},
                    "attenuation": {"type": "string",  "enum": ["0db", "6db", "11db"],
                                    "description": "Input range: 0db=1.1V 6db=2.2V 11db=3.9V"}
                },
                "required": ["channel"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "i2c_init",
            "description": "Initialise the I2C master bus on SDA and SCL pins.",
            "parameters": {
                "type": "object",
                "properties": {
                    "sda_pin": {"type": "integer", "description": "SDA GPIO pin"},
                    "scl_pin": {"type": "integer", "description": "SCL GPIO pin"},
                    "freq_hz": {"type": "integer", "description": "Bus frequency Hz (default 100000)"}
                },
                "required": ["sda_pin", "scl_pin"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "i2c_scan",
            "description": "Scan the I2C bus and return a list of found device addresses.",
            "parameters": {"type": "object", "properties": {}, "required": []}
        }
    },
    {
        "type": "function",
        "function": {
            "name": "i2c_write",
            "description": (
                "Write bytes to an I2C device (raw). "
                "For register writes include the register as the first byte in data. "
                "Example: write reg 0x10 value 0x02 → data=[0x10, 0x02]. "
                "For AHT21 init → data=[0xBE,0x08,0x00]. "
                "For ENS160 operating mode → data=[0x10,0x02]."
            ),
            "parameters": {
                "type": "object",
                "properties": {
                    "address": {"type": "integer", "description": "7-bit I2C device address (decimal)"},
                    "data":    {"type": "array", "items": {"type": "integer"},
                                "description": "Bytes to write (decimal values)"}
                },
                "required": ["address", "data"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "i2c_read",
            "description": (
                "Read bytes from an I2C device (raw). "
                "For register reads: first call i2c_write with the register byte, "
                "then call i2c_read to get the data. "
                "Returns bytes as decimal array and hex string."
            ),
            "parameters": {
                "type": "object",
                "properties": {
                    "address": {"type": "integer", "description": "7-bit I2C device address (decimal)"},
                    "length":  {"type": "integer", "description": "Number of bytes to read"}
                },
                "required": ["address", "length"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "task_deploy",
            "description": (
                "Deploy an autonomous task to the ESP32 runtime. "
                "Runs as FreeRTOS task on Core 1. Survives power cycles via NVS. "
                "Include gpio_configure and pwm_configure as setup actions. "
                "Always include a safety.safe_state_on_disconnect block."
            ),
            "parameters": {
                "type": "object",
                "properties": {
                    "task_definition_json": {
                        "type": "string",
                        "description": (
                            "Complete task definition as a JSON string. "
                            "Schema: {task_id, version, description, sources[], actions[], "
                            "conditions[], safety:{max_pwm_duty, safe_state_on_disconnect[]}}"
                        )
                    }
                },
                "required": ["task_definition_json"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "task_list",
            "description": "List all deployed tasks and their status (RUNNING/PAUSED/SAFE_STATE).",
            "parameters": {"type": "object", "properties": {}, "required": []}
        }
    },
    {
        "type": "function",
        "function": {
            "name": "task_pause",
            "description": "Pause a running task by task_id.",
            "parameters": {
                "type": "object",
                "properties": {
                    "task_id": {"type": "string", "description": "task_id from task_list"}
                },
                "required": ["task_id"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "task_resume",
            "description": "Resume a paused task.",
            "parameters": {
                "type": "object",
                "properties": {
                    "task_id": {"type": "string"}
                },
                "required": ["task_id"]
            }
        }
    },
    {
        "type": "function",
        "function": {
            "name": "task_delete",
            "description": "Delete a task: execute safe state, kill FreeRTOS task, erase NVS.",
            "parameters": {
                "type": "object",
                "properties": {
                    "task_id": {"type": "string"}
                },
                "required": ["task_id"]
            }
        }
    },
]

# ── System prompt ─────────────────────────────────────────────────────────────

SYSTEM_PROMPT = """You are PhysAgent. Control ESP32 hardware by calling tools immediately. Never explain first — just call the tool, then give a one-line result.

NATURAL LANGUAGE → TOOL (call immediately, no questions):
"pin X on/high"      → gpio_configure(pin=X,mode=OUTPUT,pull=NONE) then gpio_write(pin=X,level=1)
"pin X off/low"      → gpio_write(pin=X,level=0)
"LED on"             → gpio_configure(pin=2,mode=OUTPUT,pull=NONE) then gpio_write(pin=2,level=1)
"LED off"            → gpio_write(pin=2,level=0)
"read pin X"         → gpio_read(pin=X)
"PWM X at Y%"        → pwm_set_duty(channel=X,duty_percent=Y)
"stop PWM X"         → pwm_stop(channel=X)
"read ADC X"         → adc_read(channel=X,attenuation=11db)
"status/manifest"    → manifest_get()

RULES:
- Always gpio_configure OUTPUT before gpio_write if pin not configured yet
- Never exceed 90% PWM duty
- Motor order: configure IN1 → configure IN2 → configure PWM → write IN1 → write IN2 → set duty
- For motor forward: IN1=HIGH IN2=LOW. Reverse: IN1=LOW IN2=HIGH

I2C (addresses in DECIMAL — 0x38=56, 0x53=83):
AHT21=56: write[190,8,0] → write[172,51,0] → read 6 bytes → parse h=(b1<<12|b2<<4|b3>>4)/10485.76 t=((b3&0xF)<<16|b4<<8|b5)/5242.88-50
ENS160=83: write[16,2] → AQI:write[33]read1 → TVOC:write[34]read2-LE → eCO2:write[36]read2-LE
DO NOT call manifest_get during I2C — it crashes the connection."""

# ── WebSocket MCP call ────────────────────────────────────────────────────────

_rpc_id = 0

async def mcp_call(ws, tool_name: str, tool_input: dict) -> dict:
    global _rpc_id
    _rpc_id += 1
    request = {
        "jsonrpc": "2.0", "id": _rpc_id,
        "method":  "tools/call",
        "params":  {"name": tool_name, "arguments": tool_input}
    }
    await ws.send(json.dumps(request))
    raw  = await asyncio.wait_for(ws.recv(), timeout=10.0)
    resp = json.loads(raw)
    if "error" in resp:
        return {"error": resp["error"]}
    return resp.get("result", {})

# ── I2C chip identification ─────────────────────────────────────────────────

async def identify_i2c_devices(ws, devs: list) -> dict:
    """
    Identify I2C devices by reading their chip-ID / part-ID registers.
    Returns {address_hex: device_name}. Falls back to address-based guess.
    """
    # Database: address → (name, id_reg, read_len, expected_first_byte_or_None)
    KNOWN = {
        "0x38": ("AHT21", None, None, None),       # no WHO_AM_I; status byte only
        "0x53": ("ENS160", 0x00, 2, 0x60),         # PART_ID reg 0x00 → 0x0160
        "0x76": ("BME280", 0xD0, 1, 0x60),         # chip id reg 0xD0 → 0x60
        "0x77": ("BMP280", 0xD0, 1, 0x58),         # chip id reg 0xD0 → 0x58
        "0x68": ("MPU6050", 0x75, 1, 0x68),        # WHO_AM_I reg 0x75
        "0x48": ("ADS1115", None, None, None),
        "0x3C": ("SSD1306_OLED", None, None, None),
        "0x27": ("PCF8574_LCD", None, None, None),
        "0x29": ("VL53L0X", None, None, None),
        "0x23": ("BH1750", None, None, None),
    }

    result = {}
    for addr in devs:
        name, id_reg, rlen, expected = KNOWN.get(addr, (f"unknown({addr})", None, None, None))

        # Verify via chip-ID register if available
        if id_reg is not None:
            addr_dec = int(addr, 16)
            try:
                await mcp_call(ws, "i2c_write", {"address": addr_dec, "data": [id_reg]})
                r = await mcp_call(ws, "i2c_read", {"address": addr_dec, "length": rlen})
                b = r.get("bytes", [])
                if b and expected is not None and b[0] != expected:
                    name += f"?(id={b})"   # mismatch — flag it
            except Exception:
                pass

        result[addr] = name
    return result

# ── Pre-compiled regex patterns for the fast command router ─────────────────

_RE_PIN_SET      = re.compile(r"^(?:turn\s+)?pin\s*(\d+)\s+(on|off|high|low|1|0)$")
_RE_READ_PIN     = re.compile(r"^read\s+pin\s*(\d+)$")
_RE_READ_ADC     = re.compile(r"^read\s+adc\s*(?:channel\s+)?(\d+)$")
_RE_NEO_COLOR    = re.compile(
    r"^(?:(?:turn|make|set|fill)\s+(?:the\s+)?(?:strip|leds?|neopixels?|all)\s+)?"
    r"(red|green|blue|white|yellow|orange|purple|pink|cyan|magenta|warm|cold)\s*$"
)
_RE_BRIGHTNESS   = re.compile(r"^(?:dim|brightness)(?:\s+to)?\s+(\d+)\s*%?$")
_RE_HAS_COUNT    = re.compile(r"\b(\d+\s*(?:times?|readings?|samples?|reads?)|twice|thrice)\b")
_RE_SENSOR_KW    = re.compile(r"\b(sensors?|readings?|i2c|temperature|humidity|air\s*quality|tvoc|co2|eco2|aht21|ens160)\b")
_RE_SENSOR_VERB  = re.compile(r"\b(read|give|get|show|fetch|what|check|init)\b")
_RE_SDA          = re.compile(r"sda[=\s]*(\d+)")
_RE_SCL          = re.compile(r"scl[=\s]*(\d+)")
_RE_STOP_VERB    = re.compile(r"^(delete|stop|remove|kill|clear|cancel|end)\b")
_RE_BARE_STOP    = re.compile(r"^(delete|stop|remove|kill|clear|cancel|end|stop\s+it|stop\s+blinking|halt)$")
_RE_ALL          = re.compile(r"\b(all|every|everything)\b")
_RE_PRONOUN      = re.compile(r"\b(it|that|this|them|those)\b")
_RE_TASK_IDS     = re.compile(r"(?:blink_)?pin_\d+")
_RE_PINS_REF     = re.compile(r"pin\s*(\d+)")
_RE_PR           = re.compile(r"^(pause|resume|unpause|continue)\b")
_RE_ASYMMETRIC   = re.compile(
    r"\b(on\s*time|off\s*time|on\s*for|off\s*for|"
    r"\d+\s*ms\s*(?:on|off|pulse|high|low)|pulse|duty|"
    r"reduce.*(?:on|off)|change.*(?:on|off))\b"
)
_RE_BLINK_PERIOD = re.compile(r"every\s+(\d+(?:\.\d+)?)")
_RE_PERIOD_CHANGE = re.compile(r"(?:every|to|delay of?|make it)\s+(\d+(?:\.\d+)?)\s*s")
_RE_PERIOD_NUM   = re.compile(r"(\d+(?:\.\d+)?)\s*s")
_RE_TASK_LIST    = re.compile(r"^(?:list\s+tasks?|tasks?|task\s+list|show\s+tasks?|what.*running)$")
_RE_AGAIN        = re.compile(r"\b(again|recreate|redeploy|re-?run|restart)\b")
_RE_BLINK_TASK   = re.compile(r"(?:blink_)?pin_(\d+)")

# ── Fast command router (skip LLM for simple commands) ──────────────────────

async def try_direct_command(ws, user_input: str):
    """
    Returns a result dict if input matched a direct command pattern, else None.
    Bypasses the LLM entirely for fast, reliable execution of simple commands.
    """
    s = user_input.strip().lower()

    # ── Help ─────────────────────────────────────────────────────────────────
    if s in ("help", "?", "commands", "what can you do"):
        return (
            "PhysAgent commands (natural language works too):\n"
            "  GPIO:    'pin 2 on/off'  'LED on/off'  'read pin 4'\n"
            "  ADC:     'read adc 0'\n"
            "  Sensors: 'read sensors'  'give me readings'  (AHT21 + ENS160, auto chip-ID)\n"
            "  Blink:   'blink pin 2 every 1 second'  'blink pin 2 and pin 4 every 2s'\n"
            "           'now every 3 seconds'  (changes last blink)\n"
            "  Tasks:   'list tasks'  'pause pin 2'  'resume pin 2'\n"
            "           'delete all tasks'  'stop blinking pin 2'  'create both again'\n"
            "  State:   'status'  'manifest'\n"
            "  Complex requests (motors, custom logic) are handled by the AI model."
        )

    # LED shortcuts (pin 2)
    if s in ("led on", "led high", "led 1"):
        await mcp_call(ws, "gpio_configure", {"pin":2,"mode":"OUTPUT","pull":"NONE"})
        r = await mcp_call(ws, "gpio_write", {"pin":2,"level":1})
        return f"LED on (pin 2 HIGH)"
    if s in ("led off", "led low", "led 0"):
        r = await mcp_call(ws, "gpio_write", {"pin":2,"level":0})
        return f"LED off (pin 2 LOW)"

    # "pin X on/off/high/low/1/0"
    m = _RE_PIN_SET.match(s)
    if m:
        pin = int(m.group(1))
        level = 1 if m.group(2) in ("on","high","1") else 0
        if level == 1:
            await mcp_call(ws, "gpio_configure", {"pin":pin,"mode":"OUTPUT","pull":"NONE"})
        r = await mcp_call(ws, "gpio_write", {"pin":pin,"level":level})
        return f"Pin {pin} {'HIGH' if level else 'LOW'}"

    # "read pin X"
    m = _RE_READ_PIN.match(s)
    if m:
        pin = int(m.group(1))
        r = await mcp_call(ws, "gpio_read", {"pin":pin})
        return f"Pin {pin} = {r.get('level')}"

    # "read adc X"
    m = _RE_READ_ADC.match(s)
    if m:
        ch = int(m.group(1))
        r = await mcp_call(ws, "adc_read", {"channel":ch,"attenuation":"11db"})
        return f"ADC ch{ch} = {r.get('millivolts')}mV (raw {r.get('raw')})"

    # "off" alone — turn LED off
    # ── NeoPixel fast-path: named colors + "clear strip" ─────────────────────
    # Only fires if a strip has already been configured (so we don't grab
    # unrelated "red light" / "blue button" inputs by accident).
    if _STATE.get("neopixel_count", 0) > 0:
        COLOR_MAP = {
            "red":     (255,   0,   0),
            "green":   (0,   255,   0),
            "blue":    (0,     0, 255),
            "white":   (255, 255, 255),
            "yellow":  (255, 200,   0),
            "orange":  (255,  80,   0),
            "purple":  (128,   0, 128),
            "pink":    (255,  20, 100),
            "cyan":    (0,   255, 255),
            "magenta": (255,   0, 255),
            "warm":    (255, 140,  20),
            "cold":    (180, 220, 255),
        }
        m = _RE_NEO_COLOR.match(s)
        if m:
            c = COLOR_MAP[m.group(1)]
            r = await mcp_call(ws, "neopixel_fill",
                                {"r": c[0], "g": c[1], "b": c[2]})
            return (f"Strip → {m.group(1)} RGB{c}"
                    if r.get("success") else f"fill failed: {r.get('error')}")
        if s in ("clear strip", "clear leds", "leds off", "strip off",
                  "neopixel off", "lights off"):
            r = await mcp_call(ws, "neopixel_clear", {})
            return "Strip cleared." if r.get("success") else "clear failed"
        m = _RE_BRIGHTNESS.match(s)
        if m:
            pct = max(0, min(100, int(m.group(1))))
            r = await mcp_call(ws, "neopixel_brightness", {"percent": pct})
            return f"Brightness → {pct}%" if r.get("success") else "bright failed"

    if s == "off":
        await mcp_call(ws, "gpio_write", {"pin":2,"level":0})
        return "Pin 2 LOW"
    if s == "on":
        await mcp_call(ws, "gpio_configure", {"pin":2,"mode":"OUTPUT","pull":"NONE"})
        await mcp_call(ws, "gpio_write", {"pin":2,"level":1})
        return "Pin 2 HIGH"

    # ── I2C: init + scan + read AHT21 + read ENS160 ─────────────────────────
    # Matches any sensor-reading intent: "read sensors", "give me readings",
    # "read i2c sensors", "temperature", "humidity", "air quality", "tvoc", etc.
    # Skip Layer 1 if user gave a count ("10 readings", "5 times", "twice")
    # so Layer 2 (intent extractor) can emit count=N and loop.
    HAS_COUNT = bool(_RE_HAS_COUNT.search(s))
    sensor_intent = (not HAS_COUNT) and (
        bool(_RE_SENSOR_KW.search(s)) and bool(_RE_SENSOR_VERB.search(s))
        or s in ("readings", "sensors", "read sensors", "init i2c")
    )
    if sensor_intent:
        sda_m = _RE_SDA.search(s)
        scl_m = _RE_SCL.search(s)
        sda = int(sda_m.group(1)) if sda_m else _STATE.get("i2c_sda", 21)
        scl = int(scl_m.group(1)) if scl_m else _STATE.get("i2c_scl", 22)
        _STATE["i2c_sda"], _STATE["i2c_scl"] = sda, scl
        m = True
    else:
        m = False
    if m:
        await mcp_call(ws, "i2c_init", {"sda_pin": sda, "scl_pin": scl})
        scan = await mcp_call(ws, "i2c_scan", {})
        devs = scan.get("devices", [])

        # ── Chip-ID auto-detection ──────────────────────────────────────────
        # Known device database: address → (name, id_register, expected_id_bytes)
        identified = await identify_i2c_devices(ws, devs)
        id_summary = ", ".join(f"{a}={n}" for a, n in identified.items())
        result_lines = [f"I2C SDA={sda} SCL={scl}  detected: {id_summary or devs}"]

        # AHT21 at 0x38 (56)
        if "0x38" in devs:
            await mcp_call(ws, "i2c_write", {"address": 56, "data": [190, 8, 0]})
            await mcp_call(ws, "i2c_write", {"address": 56, "data": [172, 51, 0]})
            await asyncio.sleep(0.1)  # AHT21 needs 80ms measurement time
            r = await mcp_call(ws, "i2c_read", {"address": 56, "length": 6})
            b = r.get("bytes", [0]*6)
            if len(b) == 6 and not (b[0] & 0x80):  # not busy
                h_raw = (b[1] << 12) | (b[2] << 4) | (b[3] >> 4)
                t_raw = ((b[3] & 0xF) << 16) | (b[4] << 8) | b[5]
                humidity    = h_raw / 1048576 * 100
                temperature = t_raw / 1048576 * 200 - 50
                result_lines.append(f"AHT21:  {temperature:.1f}°C  {humidity:.1f}%RH")
            else:
                result_lines.append(f"AHT21:  busy or bad data {b}")

        # ENS160 at 0x53 (83)
        if "0x53" in devs:
            await mcp_call(ws, "i2c_write", {"address": 83, "data": [16, 2]})  # mode=standard
            await asyncio.sleep(0.05)
            await mcp_call(ws, "i2c_write", {"address": 83, "data": [33]})
            aqi  = await mcp_call(ws, "i2c_read", {"address": 83, "length": 1})
            await mcp_call(ws, "i2c_write", {"address": 83, "data": [34]})
            tvoc = await mcp_call(ws, "i2c_read", {"address": 83, "length": 2})
            await mcp_call(ws, "i2c_write", {"address": 83, "data": [36]})
            eco2 = await mcp_call(ws, "i2c_read", {"address": 83, "length": 2})
            aqi_b  = aqi.get("bytes",  [0])
            tvoc_b = tvoc.get("bytes", [0,0])
            eco2_b = eco2.get("bytes", [0,0])
            tvoc_val = tvoc_b[0] + tvoc_b[1] * 256
            eco2_val = eco2_b[0] + eco2_b[1] * 256
            result_lines.append(f"ENS160: AQI={aqi_b[0]}  TVOC={tvoc_val}ppb  eCO2={eco2_val}ppm")

        return "\n".join(result_lines)

    # ── STOP / DELETE intent (checked BEFORE blink-deploy) ──────────────────
    # Catches: "delete all tasks", "stop blinking", "stop blinking pin 2",
    #          "delete blink pin 2 task", "stop pin 2 and pin 4", "delete it"
    STOP_VERB = _RE_STOP_VERB.match(s)
    if STOP_VERB:
        # Fetch live task list once
        tl = await mcp_call(ws, "task_list", {})
        live = [t["task_id"] for t in tl.get("tasks", [])]

        # Bare "stop" / "delete" / "kill" (no qualifier) → smart default:
        # delete last_tasks if known, else every running task.
        bare = _RE_BARE_STOP.fullmatch(s)
        if bare:
            if not live:
                return "No tasks to delete."
            targets = [t for t in _STATE.get("last_tasks", []) if t in live] or live
            for tid in targets:
                await mcp_call(ws, "task_delete", {"task_id": tid})
                await asyncio.sleep(0.05)
            _STATE["last_tasks"] = targets
            return f"Deleted {len(targets)} task(s): {', '.join(targets)}"

        # "all" / "everything" / "all blinking" → delete every running task
        if _RE_ALL.search(s) or s in ("stop blinking", "stop all"):
            if not live:
                return "No tasks to delete."
            for tid in live:
                await mcp_call(ws, "task_delete", {"task_id": tid})
                await asyncio.sleep(0.05)
            _STATE["last_tasks"] = live
            return f"Deleted all {len(live)} task(s): {', '.join(live)}"

        # pronoun → last deployed
        if _RE_PRONOUN.search(s) and _STATE.get("last_tasks"):
            ids = [t for t in _STATE["last_tasks"]]
        else:
            # explicit task ids (both naming conventions), or pin numbers
            ids = _RE_TASK_IDS.findall(s)
            if not ids:
                pins_ref = _RE_PINS_REF.findall(s)
                # Expand each pin reference into BOTH possible task_ids so
                # we sweep up legacy "blink_pin_N" tasks AND new "pin_N" tasks.
                ids = []
                for p in pins_ref:
                    ids.extend([f"pin_{p}", f"blink_pin_{p}"])
            if not ids and "blink" in s:
                # "stop blinking" with no pin → delete all blink/pin tasks
                ids = [t for t in live if t.startswith(("pin_", "blink_pin_"))]
        # keep only ids that actually exist
        ids = [i for i in ids if i in live] or ids
        if ids:
            res = []
            for tid in ids:
                r = await mcp_call(ws, "task_delete", {"task_id": tid})
                res.append(f"{tid} {'✓' if r.get('success') else '✗'}")
                await asyncio.sleep(0.05)
            return "Deleted: " + ", ".join(res)
        return f"Nothing matched to delete. Running tasks: {live or 'none'}"

    # ── Pause / Resume: "pause pin 2", "resume blink_pin_2", "pause all" ────
    PR = _RE_PR.match(s)
    if PR:
        action = "task_pause" if PR.group(1) == "pause" else "task_resume"
        tl = await mcp_call(ws, "task_list", {})
        live = [t["task_id"] for t in tl.get("tasks", [])]
        if _RE_ALL.search(s):
            ids = live
        else:
            # accept both naming conventions, prefer new "pin_N"
            ids = _RE_TASK_IDS.findall(s)
            if not ids:
                pin_refs = _RE_PINS_REF.findall(s)
                ids = []
                for p in pin_refs:
                    ids.extend([f"pin_{p}", f"blink_pin_{p}"])
        ids = [i for i in ids if i in live] or ids
        if ids:
            res = []
            for tid in ids:
                r = await mcp_call(ws, action, {"task_id": tid})
                res.append(f"{tid} {'✓' if r.get('success') else '✗'}")
            verb = "Paused" if action == "task_pause" else "Resumed"
            return f"{verb}: " + ", ".join(res)
        return f"No matching task. Running: {live or 'none'}"

    # ── Blink: "blink pin X [and Y] every Z sec"  or  "now every Z sec" ──────
    pins = []
    period = None

    # Asymmetric keywords → skip Layer 1 so the LLM intent extractor (Layer 2)
    # can route to dispatch with on_ms/off_ms. Layer 1 here only handles
    # symmetric blink.
    ASYMMETRIC = _RE_ASYMMETRIC.search(s)
    if ASYMMETRIC:
        pass  # fall through; Layer 2 will handle it
    elif ("blink" in s or "toggle" in s) and not STOP_VERB:
        pins = [int(p) for p in _RE_PINS_REF.findall(s)]
        if not pins and "led" in s:
            pins = [2]   # onboard LED
        mp = _RE_BLINK_PERIOD.search(s)
        period = float(mp.group(1)) if mp else None
    # "now every 3 sec" / "change to 3 seconds" — reuse last blinked pin(s)
    elif _RE_PERIOD_CHANGE.search(s) and _STATE.get("last_blink_pins"):
        pins = _STATE["last_blink_pins"]
        period = float(_RE_PERIOD_NUM.search(s).group(1))

    if pins:
        if period is None:
            period = 1.0
        interval_ms = int(period * 1000 / 2)
        deployed = []
        for pin in pins:
            task_id = f"pin_{pin}"
            # Redeploy: clear BOTH naming conventions on this pin
            await mcp_call(ws, "task_delete", {"task_id": task_id})
            await mcp_call(ws, "task_delete", {"task_id": f"blink_pin_{pin}"})
            await asyncio.sleep(0.08)
            td = {"task_id": task_id, "version": 1,
                  "description": f"Blink pin {pin} every {period}s", "sources": [],
                  "actions": [{"id":"cfg","type":"gpio_configure","pin":pin,"mode":"OUTPUT","pull":"NONE"}],
                  "conditions": [], "toggle": {"pin": pin, "interval_ms": interval_ms},
                  "safety": {"max_pwm_duty":90.0,
                             "safe_state_on_disconnect":[{"type":"gpio_write","pin":pin,"level":0}]}}
            r = await mcp_call(ws, "task_deploy", {"task_definition_json": json.dumps(td)})
            if r.get("success"):
                deployed.append(task_id)
                _STATE[f"period_{pin}"] = period
        if deployed:
            _STATE["last_blink_pins"] = pins
            _STATE["last_tasks"] = deployed
            pin_list = ", ".join(f"pin {p}" for p in pins)
            return f"Blinking {pin_list} every {period}s (concurrent, survives reboot)."
        return "Deploy failed."

    # ── List tasks ───────────────────────────────────────────────────────────
    if _RE_TASK_LIST.match(s):
        r = await mcp_call(ws, "task_list", {})
        tasks = r.get("tasks", [])
        if not tasks:
            return "No tasks running."
        lines = [f"  • {t['task_id']}: {t['description']} [{t['status']}]" for t in tasks]
        return f"{len(tasks)} task(s) running:\n" + "\n".join(lines)

    # (delete/stop handled earlier by the STOP_VERB block)

    # ── Recreate / again: "create both again", "redeploy", "do it again" ─────
    if _RE_AGAIN.search(s) and _STATE.get("last_tasks"):
        recreated = []
        for tid in _STATE["last_tasks"]:
            mm = _RE_BLINK_TASK.match(tid)
            if mm:
                pin = int(mm.group(1))
                period = _STATE.get(f"period_{pin}", 1.0)
                interval_ms = int(period * 1000 / 2)
                await mcp_call(ws, "task_delete", {"task_id": tid})
                await asyncio.sleep(0.05)
                td = {"task_id": tid, "version": 1,
                      "description": f"Blink pin {pin} every {period}s", "sources": [],
                      "actions": [{"id":"cfg","type":"gpio_configure","pin":pin,"mode":"OUTPUT","pull":"NONE"}],
                      "conditions": [], "toggle": {"pin": pin, "interval_ms": interval_ms},
                      "safety": {"max_pwm_duty":90.0,
                                 "safe_state_on_disconnect":[{"type":"gpio_write","pin":pin,"level":0}]}}
                r = await mcp_call(ws, "task_deploy", {"task_definition_json": json.dumps(td)})
                if r.get("success"):
                    recreated.append(tid)
        if recreated:
            return f"Recreated: {', '.join(recreated)}"

    # "status" or "manifest"
    if s in ("status", "manifest", "state", "show state", "show everything", "what is configured"):
        mm = await mcp_call(ws, "manifest_get", {})
        return (f"Device {mm['device']['id']}  heap={mm['device']['free_heap_bytes']}B\n"
                f"GPIO: {mm.get('configured_gpio',[])}\n"
                f"PWM:  {mm.get('configured_pwm',[])}\n"
                f"ADC:  {mm.get('configured_adc',[])}\n"
                f"I2C:  {mm.get('i2c',[])}\n"
                f"Tasks: {mm.get('running_tasks',[])}")

    return None

# ── Agentic loop ──────────────────────────────────────────────────────────────

async def agent_turn(client: OpenAI, ws, messages: list, user_input: str) -> str:
    """One full agentic turn — handles all tool calls until final text reply."""
    messages.append({"role": "user", "content": user_input})
    tool_results_summary = []

    while True:
        response = client.chat.completions.create(
            model=OLLAMA_MODEL,
            messages=messages,
            tools=TOOLS,
            tool_choice="required",
            extra_body={"options": {"num_gpu": 99, "num_ctx": 4096}}
        )

        msg = response.choices[0].message

        # No tool calls — done
        if not msg.tool_calls:
            messages.append({"role": "assistant", "content": msg.content or ""})
            # If model gave no text but we have results, summarise them
            if not (msg.content or "").strip() and tool_results_summary:
                return "Done: " + " | ".join(tool_results_summary)
            return msg.content or ""

        # Add assistant message with tool calls to history
        messages.append(msg)

        # Execute every tool call
        for tc in msg.tool_calls:
            name = tc.function.name
            try:
                args = json.loads(tc.function.arguments)
            except json.JSONDecodeError:
                args = {}

            print(f"  -> {name}({json.dumps(args, separators=(',',':'))})")

            try:
                result = await mcp_call(ws, name, args)
            except asyncio.TimeoutError:
                result = {"error": "ESP32 timeout"}
            except Exception as e:
                result = {"error": str(e)}

            preview = json.dumps(result, separators=(',', ':'))
            print(f"  <- {preview[:180]}{'...' if len(preview) > 180 else ''}")

            # Collect short summary for fallback reply
            ok = result.get("success", True)
            tool_results_summary.append(f"{name} {'✓' if ok else '✗'}")

            messages.append({
                "role":         "tool",
                "tool_call_id": tc.id,
                "content":      json.dumps(result)
            })

        # Loop — Groq will process results and either call more tools or end

# ── Main ──────────────────────────────────────────────────────────────────────

async def main():
    client = OpenAI(base_url=OLLAMA_BASE, api_key="ollama")
    try:
        client.models.list()
    except Exception:
        print("Ollama not running — starting it...")
        import subprocess, time
        subprocess.Popen(["ollama", "serve"],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        # Poll for ready instead of fixed sleep
        for _ in range(20):
            time.sleep(0.5)
            try:
                client.models.list(); break
            except Exception:
                continue

    print(f"\nPhysAgent — {OLLAMA_MODEL} (local GPU) + ESP32")

    # Preload model on GPU so the first prompt isn't a cold start
    print("Warming up model on GPU...")
    from intent_extractor import preload_model
    info = preload_model()
    if info.get("ok"):
        layers = info.get("gpu_layers") or "?"
        vram   = info.get("vram_mb")
        gpu_msg = f"layers={layers}" + (f", VRAM={vram}MB" if vram else "")
        print(f"  ✓ {OLLAMA_MODEL} loaded ({gpu_msg})")
    else:
        print(f"  ⚠ preload failed: {info.get('error','unknown')}")

    print(f"Connecting to {ESP32_URI} ...")

    # ping_interval=None disables client keepalive so a slow ESP32 operation
    # (e.g. the ~1s I2C bus scan) doesn't trigger a 1011 keepalive timeout.
    async def connect():
        return await websockets.connect(ESP32_URI, ping_interval=None,
                                        open_timeout=15, max_size=2**20)

    try:
        ws = await connect()
    except OSError:
        print(f"Cannot connect to {ESP32_URI} — is the ESP32 on the network?")
        sys.exit(1)

    print("Connected.\n")
    print("Fetching device manifest...")
    manifest = await mcp_call(ws, "manifest_get", {})
    dev = manifest.get("device", {})
    print(f"Device: {dev.get('id','?')}  heap={dev.get('free_heap_bytes','?')}B  "
          f"wifi={dev.get('wifi_ssid','?')}")
    print(f"State:  {len(manifest.get('configured_gpio',[]))} gpio  "
          f"{len(manifest.get('configured_pwm',[]))} pwm  "
          f"{len(manifest.get('configured_adc',[]))} adc  "
          f"{len(manifest.get('running_tasks',[]))} tasks")
    print("Type 'help' for commands, 'exit' to quit.\n")

    messages = [
        {"role": "system", "content": SYSTEM_PROMPT},
        {"role": "user",   "content": f"Device manifest:\n{json.dumps(manifest)}\nReady."},
        {"role": "assistant", "content": "Ready. What would you like me to do?"},
    ]

    async def ensure_connected(ws):
        """Reconnect if the socket is closed. Returns a live ws."""
        if ws.state.name == "OPEN":
            return ws
        print("[reconnecting to ESP32...]")
        for attempt in range(5):
            try:
                return await connect()
            except OSError:
                await asyncio.sleep(1)
        print("Reconnect failed — ESP32 unreachable.")
        return None

    # REPL
    while True:
        try:
            user_input = input("You: ").strip()
        except (EOFError, KeyboardInterrupt):
            print("\nDisconnected.")
            break

        if not user_input:
            continue
        if user_input.lower() in ("exit", "quit", "q"):
            print("Disconnected.")
            break

        # Ensure connection is alive (auto-reconnect)
        ws = await ensure_connected(ws)
        if ws is None:
            break

        try:
            # Layer 1: existing regex router — instant, no LLM
            direct = await try_direct_command(ws, user_input)
            if direct is not None:
                print(f"\nAgent: {direct}\n")
                continue

            # Layer 2: constrained intent extraction (LLM → JSON only)
            from intent_extractor import extract_intent
            from dispatcher       import dispatch
            intent = extract_intent(
                user_input,
                last_pins      = _STATE.get("last_pins"),
                last_period_ms = _STATE.get("last_period_ms"),
                last_on_ms     = _STATE.get("last_on_ms"),
                last_off_ms    = _STATE.get("last_off_ms"),
            )
            intent.setdefault("_raw", user_input)
            print(f"[intent] {json.dumps({k:v for k,v in intent.items() if k != '_raw'})}")

            # Layer 3: deterministic dispatch
            reply = await dispatch(ws, intent)
            print(f"\nAgent: {reply}\n")
        except websockets.ConnectionClosed:
            print("\n[connection dropped — will reconnect on next command]\n")
        except Exception as e:
            print(f"\n[error: {e}]\n")

    try:
        await ws.close()
    except Exception:
        pass


if __name__ == "__main__":
    asyncio.run(main())
