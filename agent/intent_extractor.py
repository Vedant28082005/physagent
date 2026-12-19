"""
Layer 2 — Constrained intent extraction.

Calls llama3-groq-tool-use:8b with a tightly constrained system prompt that
forces JSON-only output. Python then builds all complex tool calls — the model
never generates task_deploy JSON or any nested structures.
"""
import json
import re
import ollama

MODEL = "llama3-groq-tool-use:8b"

SYSTEM_PROMPT = """You are an intent extractor for a hardware control agent.

You MUST output ONLY a single valid JSON object. No prose. No explanation. No markdown. No code fences. No backticks. Just the raw JSON object.

The JSON must have an "action" field. Valid actions are:
- gpio_set        : set a GPIO pin high or low
- gpio_read       : read a GPIO pin's level
- gpio_watch      : enable edge-triggered interrupt on a pin
- gpio_events     : drain queued interrupt events for a pin
- gpio_unwatch    : disable interrupt on a pin
- adc_read        : read an analog channel
- read_sensors    : read I2C sensors (AHT21 + ENS160)
- neopixel_configure : initialise a WS2812B/SK6812 strip on a pin
- neopixel_set    : set a single pixel's colour
- neopixel_fill   : fill the whole strip with one colour
- neopixel_clear  : turn the strip off
- neopixel_bright : set global brightness 0-100%
- blink           : make pins blink periodically
- motor_run       : run a DC motor with direction and speed
- list_tasks      : list running tasks
- pause_task      : pause a running task
- resume_task     : resume a paused task
- delete_task     : delete one or more tasks
- status          : show device manifest
- host_save       : write a file in the user's workspace (csv/json/text)
- host_read       : read a file from the workspace
- host_list       : list files in the workspace
- host_open       : open a URL or workspace file with the default app
- host_info       : show the workspace path
- log_sensors     : repeatedly read sensors AND append them to a CSV log
- unknown         : input cannot be mapped to any action

Schema for each action:

gpio_set:        {"action":"gpio_set","pins":[<int>,...],"level":0|1}
gpio_read:       {"action":"gpio_read","pins":[<int>,...]}
gpio_watch:      {"action":"gpio_watch","pins":[<int>,...],"edge":"RISING"|"FALLING"|"BOTH"}
gpio_events:     {"action":"gpio_events","pins":[<int>, optional]}
gpio_unwatch:    {"action":"gpio_unwatch","pins":[<int>,...]}
adc_read:        {"action":"adc_read","pins":[<channel_int>]}
neopixel_configure: {"action":"neopixel_configure","pin":<int>,"count":<int>,"model":"ws2812"|"sk6812"}
neopixel_set:    {"action":"neopixel_set","index":<int>,"r":<0-255>,"g":<0-255>,"b":<0-255>}
neopixel_fill:   {"action":"neopixel_fill","r":<0-255>,"g":<0-255>,"b":<0-255>}
neopixel_clear:  {"action":"neopixel_clear"}
neopixel_bright: {"action":"neopixel_bright","percent":<0-100>}

read_sensors:    {"action":"read_sensors","count":<int>}
                 - count is how many readings to take sequentially (default 1)
                 - one second pause between readings
blink:           {"action":"blink","pins":[<int>,...],"period_ms":<int>}
                 Optional fields for asymmetric blink (on time != off time):
                 "on_ms":<int>,"off_ms":<int>
                 - period_ms is the total cycle (on + off)
                 - on_ms is how long the pin stays HIGH each cycle
                 - off_ms is how long the pin stays LOW each cycle
                 - If user gives only on_ms, set off_ms = period_ms - on_ms
                 - If user gives only off_ms, set on_ms = period_ms - off_ms
motor_run:       {"action":"motor_run","pins":[<dirA>,<dirB>,<pwmPin>],"direction":"forward"|"reverse","duty_percent":<float>}
list_tasks:      {"action":"list_tasks"}
pause_task:      {"action":"pause_task","target_task":"<task_id>"}
resume_task:     {"action":"resume_task","target_task":"<task_id>"}
delete_task:     {"action":"delete_task","target_task":"<task_id>" | "all"}
status:          {"action":"status"}

host_save:       {"action":"host_save","filename":"<str>","format":"csv"|"json"|"text",
                  "content":<any>,"append":<bool, optional>}
                 - For csv, content is {"headers":[..],"rows":[[..],..]}
                 - For json, content is any JSON-serialisable object
                 - For text, content is a string
host_read:       {"action":"host_read","filename":"<str>"}
host_list:       {"action":"host_list","pattern":"<glob, optional>"}
host_open:       {"action":"host_open","target":"<url-or-filename>"}
host_info:       {"action":"host_info"}

log_sensors:     {"action":"log_sensors","filename":"<str>","count":<int>}
                 - Reads sensors `count` times (1s between) and appends each
                   reading as a row in the CSV

unknown:         {"action":"unknown"}

Examples:

input: pin 2 on
output: {"action":"gpio_set","pins":[2],"level":1}

input: turn off led
output: {"action":"gpio_set","pins":[2],"level":0}

input: read pin 4
output: {"action":"gpio_read","pins":[4]}

input: read adc channel 0
output: {"action":"adc_read","pins":[0]}

input: i have a 30 led strip on pin 5
output: {"action":"neopixel_configure","pin":5,"count":30,"model":"ws2812"}

input: setup neopixel on pin 4 with 16 leds
output: {"action":"neopixel_configure","pin":4,"count":16,"model":"ws2812"}

input: turn all leds red
output: {"action":"neopixel_fill","r":255,"g":0,"b":0}

input: fill strip with blue
output: {"action":"neopixel_fill","r":0,"g":0,"b":255}

input: make led 5 green
output: {"action":"neopixel_set","index":5,"r":0,"g":255,"b":0}

input: set pixel 0 to purple
output: {"action":"neopixel_set","index":0,"r":128,"g":0,"b":128}

input: turn off the leds
output: {"action":"neopixel_clear"}

input: clear the strip
output: {"action":"neopixel_clear"}

input: dim the leds to 30 percent
output: {"action":"neopixel_bright","percent":30}

input: full brightness
output: {"action":"neopixel_bright","percent":100}

input: watch pin 4 for button presses
output: {"action":"gpio_watch","pins":[4],"edge":"FALLING"}

input: watch pin 5 for any edge
output: {"action":"gpio_watch","pins":[5],"edge":"BOTH"}

input: any button presses on pin 4 yet
output: {"action":"gpio_events","pins":[4]}

input: stop watching pin 4
output: {"action":"gpio_unwatch","pins":[4]}

input: read sensors
output: {"action":"read_sensors","count":1}

input: read sensors 5 times
output: {"action":"read_sensors","count":5}

input: give me 10 readings
output: {"action":"read_sensors","count":10}

input: read sensors 3 times please
output: {"action":"read_sensors","count":3}

input: take 20 sensor samples
output: {"action":"read_sensors","count":20}

input: blink pin 4 every 2 seconds
output: {"action":"blink","pins":[4],"period_ms":2000}

input: blink pin 2 and pin 5 every 1 second
output: {"action":"blink","pins":[2,5],"period_ms":1000}

input: now every 3 seconds
output: {"action":"blink","pins":[<LAST_PINS>],"period_ms":3000}

input: blink pin 2 every 3 seconds with 500ms on time
output: {"action":"blink","pins":[2],"period_ms":3000,"on_ms":500,"off_ms":2500}

input: blink pin 4 on for 200ms off for 800ms
output: {"action":"blink","pins":[4],"period_ms":1000,"on_ms":200,"off_ms":800}

input: blink pin 2 every 2 seconds with 100ms pulse
output: {"action":"blink","pins":[2],"period_ms":2000,"on_ms":100,"off_ms":1900}

input: reduce the on time to 500ms
output: {"action":"blink","pins":[<LAST_PINS>],"period_ms":<LAST_PERIOD_MS>,"on_ms":500,"off_ms":<LAST_OFF_MS>}

input: blink pin 2 with 500ms on time
output: {"action":"blink","pins":[2],"period_ms":1000,"on_ms":500,"off_ms":500}

input: motor driver on d23 d24 pwm d25 run forward at 60 percent
output: {"action":"motor_run","pins":[23,24,25],"direction":"forward","duty_percent":60.0}

input: slow it down to 30 percent
output: {"action":"motor_run","pins":[<LAST_PINS>],"direction":"forward","duty_percent":30.0}

input: stop the motor
output: {"action":"motor_run","pins":[<LAST_PINS>],"direction":"forward","duty_percent":0.0}

input: list tasks
output: {"action":"list_tasks"}

input: delete all tasks
output: {"action":"delete_task","target_task":"all"}

input: stop blinking pin 2
output: {"action":"pause_task","target_task":"pin_2"}

input: resume pin 2
output: {"action":"resume_task","target_task":"pin_2"}

input: status
output: {"action":"status"}

input: log 10 sensor readings to readings.csv
output: {"action":"log_sensors","filename":"readings.csv","count":10}

input: save sensor data to today.csv every second for 60 seconds
output: {"action":"log_sensors","filename":"today.csv","count":60}

input: save the motor config to motor.json
output: {"action":"host_save","filename":"motor.json","format":"json","content":{}}

input: save this note: "calibration done at 3pm" to notes.md
output: {"action":"host_save","filename":"notes.md","format":"text","content":"calibration done at 3pm","append":true}

input: read notes.md
output: {"action":"host_read","filename":"notes.md"}

input: list files
output: {"action":"host_list"}

input: list csv files
output: {"action":"host_list","pattern":"*.csv"}

input: open the dashboard
output: {"action":"host_open","target":"dashboard.html"}

input: open google
output: {"action":"host_open","target":"https://google.com"}

input: where do you save files
output: {"action":"host_info"}

input: tell me a joke
output: {"action":"unknown"}

input: hello there
output: {"action":"unknown"}

Remember: output ONLY the JSON object, nothing else."""


_RE_FENCE_START = re.compile(r"^```(?:json)?\s*")
_RE_FENCE_END   = re.compile(r"\s*```\s*$")
_RE_JSON_BLOCK  = re.compile(r"\{.*\}", re.DOTALL)


def _strip_fences(s: str) -> str:
    """Remove markdown code fences and backticks the model may add."""
    s = s.strip()
    s = _RE_FENCE_START.sub("", s)
    s = _RE_FENCE_END.sub("", s)
    s = s.strip("`").strip()
    m = _RE_JSON_BLOCK.search(s)
    if m:
        s = m.group(0)
    return s


def extract_intent(user_input: str, last_pins: list = None,
                     last_period_ms: int = None,
                     last_on_ms:     int = None,
                     last_off_ms:    int = None) -> dict:
    """
    Extract a structured intent JSON from natural-language input.

    Returns a dict with at least an "action" field. On any parse failure,
    returns {"action": "unknown"} — never raises.
    """
    user_msg = user_input.strip()
    ctx_parts = []
    if last_pins:                ctx_parts.append(f"last_pins = {last_pins}")
    if last_period_ms is not None: ctx_parts.append(f"last_period_ms = {last_period_ms}")
    if last_on_ms     is not None: ctx_parts.append(f"last_on_ms = {last_on_ms}")
    if last_off_ms    is not None: ctx_parts.append(f"last_off_ms = {last_off_ms}")
    if ctx_parts:
        user_msg = f"{user_msg}\n\n[CONTEXT: " + "; ".join(ctx_parts) + "]"

    try:
        response = ollama.chat(
            model=MODEL,
            messages=[
                {"role": "system", "content": SYSTEM_PROMPT},
                {"role": "user",   "content": user_msg},
            ],
            options={
                "temperature": 0,
                "num_gpu":     99,
                "num_ctx":     4096,
            },
            keep_alive="30m",   # keep model in VRAM between calls
        )
    except Exception as e:
        print(f"[intent_extractor] ollama call failed: {e}")
        return {"action": "unknown", "_raw": user_input}

    raw = response.get("message", {}).get("content", "")
    cleaned = _strip_fences(raw)

    # Replace <LAST_*> placeholders the model may have echoed from examples
    if "<LAST_PINS>" in cleaned and last_pins:
        cleaned = cleaned.replace("<LAST_PINS>", ",".join(str(p) for p in last_pins))
    if "<LAST_PERIOD_MS>" in cleaned and last_period_ms is not None:
        cleaned = cleaned.replace("<LAST_PERIOD_MS>", str(last_period_ms))
    if "<LAST_ON_MS>" in cleaned and last_on_ms is not None:
        cleaned = cleaned.replace("<LAST_ON_MS>", str(last_on_ms))
    if "<LAST_OFF_MS>" in cleaned and last_off_ms is not None:
        cleaned = cleaned.replace("<LAST_OFF_MS>", str(last_off_ms))
    # If the model left placeholders we couldn't fill, treat as unknown
    if "<LAST_" in cleaned:
        return {"action": "unknown", "_raw": user_input}

    try:
        intent = json.loads(cleaned)
        if not isinstance(intent, dict) or "action" not in intent:
            return {"action": "unknown", "_raw": user_input}
        return intent
    except json.JSONDecodeError:
        return {"action": "unknown", "_raw": user_input}


# ── Chat fallback for non-action inputs ──────────────────────────────────────

CHAT_SYSTEM_PROMPT = """You are PhysAgent, a friendly assistant embedded in an
ESP32 hardware control system. The user just said something that wasn't a
hardware command.

If they greeted you, greet back briefly.
If they asked about you, explain: "I control an ESP32 over WebSocket. I can
toggle GPIO pins, drive motors via PWM, read ADC channels, read I2C sensors
(AHT21, ENS160 etc.), and deploy autonomous tasks that survive power cycle.
Try 'help' to see commands."
If they asked an unrelated question, politely redirect to hardware control.

Keep replies under 3 sentences. Do not output JSON. Plain text only."""


def chat_reply(user_input: str) -> str:
    """Friendly conversational fallback for inputs that don't map to actions."""
    try:
        response = ollama.chat(
            model=MODEL,
            messages=[
                {"role": "system", "content": CHAT_SYSTEM_PROMPT},
                {"role": "user",   "content": user_input},
            ],
            options={"temperature": 0.3, "num_gpu": 99, "num_ctx": 2048},
            keep_alive="30m",
        )
        return response.get("message", {}).get("content", "").strip() or \
               "Hi — try 'help' to see what I can do."
    except Exception:
        return "Hi — try 'help' to see what I can do."


# ── Model preload helper ─────────────────────────────────────────────────────

def preload_model() -> dict:
    """
    Touch the model with a tiny inference so the first real call is instant.
    Returns {ok, gpu_layers, vram_mb} for the banner.
    """
    info = {"ok": False, "gpu_layers": None, "vram_mb": None}
    try:
        ollama.chat(
            model=MODEL,
            messages=[{"role": "user", "content": "ok"}],
            options={"temperature": 0, "num_gpu": 99, "num_ctx": 1024},
            keep_alive="30m",
        )
        info["ok"] = True
    except Exception as e:
        info["error"] = str(e)
        return info
    # Probe GPU usage
    try:
        ps = ollama.ps()
        for m in ps.get("models", []):
            if m.get("name", "").startswith(MODEL.split(":")[0]):
                # size_vram is bytes loaded on GPU
                vram = m.get("size_vram", 0)
                size = m.get("size", 0) or 1
                info["vram_mb"]    = round(vram / 1024 / 1024)
                info["gpu_layers"] = (
                    "ALL" if vram >= 0.9 * size else
                    "partial" if vram > 0 else
                    "CPU only"
                )
                break
    except Exception:
        pass
    return info
