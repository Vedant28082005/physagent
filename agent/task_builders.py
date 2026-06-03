"""
Deterministic task_deploy JSON builders.

The LLM never generates these structures. Python builds them so the JSON is
always syntactically valid and matches the firmware's task schema exactly.
"""
import json


def build_blink_task(pins: list, period_ms: int,
                       on_ms: int = None, off_ms: int = None) -> list:
    """
    Build task_deploy JSON for blinking the given pins.

    Symmetric (default): period_ms is the FULL cycle; on and off are each
                         period_ms // 2.
    Asymmetric: pass on_ms and/or off_ms to override. If only on_ms is given,
                off_ms defaults to (period_ms - on_ms).

    Returns a list of {"task_definition_json": "..."} payloads, one per pin
    (each runs as its own FreeRTOS task on Core 1, paused/deleted independently).
    """
    period_ms = max(2, int(period_ms))
    if on_ms is not None or off_ms is not None:
        on_ms  = int(on_ms)  if on_ms  is not None else max(1, period_ms - int(off_ms))
        off_ms = int(off_ms) if off_ms is not None else max(1, period_ms - on_ms)
        toggle_fields = {"on_ms": on_ms, "off_ms": off_ms}
        desc_extra = f" (on={on_ms}ms off={off_ms}ms)"
    else:
        toggle_fields = {"interval_ms": max(1, period_ms // 2)}
        desc_extra = ""

    deploys = []
    for pin in pins:
        toggle = {"pin": int(pin), **toggle_fields}
        task = {
            "task_id":     f"pin_{pin}",
            "version":     1,
            "description": f"Blink pin {pin} every {period_ms}ms{desc_extra}",
            "sources":     [],
            "actions": [
                {"id": "cfg", "type": "gpio_configure",
                 "pin": int(pin), "mode": "OUTPUT", "pull": "NONE"}
            ],
            "conditions":  [],
            "toggle":      toggle,
            "safety": {
                "max_pwm_duty": 90.0,
                "safe_state_on_disconnect": [
                    {"type": "gpio_write", "pin": int(pin), "level": 0}
                ],
            },
        }
        deploys.append({"task_definition_json": json.dumps(task)})
    return deploys


def build_motor_task(pins: list, direction: str, duty_percent: float) -> dict:
    """
    Build a task_deploy JSON for a DC motor.

    pins[0] = direction pin A
    pins[1] = direction pin B
    pins[2] = PWM enable pin
    direction = "forward" (A=HIGH, B=LOW) or "reverse" (A=LOW, B=HIGH)
    """
    a, b, pwm_pin = int(pins[0]), int(pins[1]), int(pins[2])
    duty = float(duty_percent)
    forward = (direction or "forward").lower() == "forward"
    level_a = 1 if forward else 0
    level_b = 0 if forward else 1

    task = {
        "task_id":     "motor_0",
        "version":     1,
        "description": f"Motor {direction} at {duty:.1f}%",
        "sources":     [],
        "actions": [
            {"id": "cfg_a",  "type": "gpio_configure",
             "pin": a, "mode": "OUTPUT", "pull": "NONE"},
            {"id": "cfg_b",  "type": "gpio_configure",
             "pin": b, "mode": "OUTPUT", "pull": "NONE"},
            {"id": "cfg_pwm","type": "pwm_configure",
             "channel": 0, "pin": pwm_pin,
             "freq_hz": 20000, "resolution_bits": 10},
            {"id": "dir_a",  "type": "gpio_write", "pin": a, "level": level_a},
            {"id": "dir_b",  "type": "gpio_write", "pin": b, "level": level_b},
            {"id": "spd",    "type": "pwm_set_duty",
             "channel": 0, "duty_percent": duty},
        ],
        "conditions": [],
        "safety": {
            "max_pwm_duty": 90.0,
            "safe_state_on_disconnect": [
                {"type": "pwm_set_duty", "channel": 0, "duty_percent": 0.0},
                {"type": "gpio_write",   "pin": a, "level": 0},
                {"type": "gpio_write",   "pin": b, "level": 0},
            ],
        },
    }
    return {"task_definition_json": json.dumps(task)}


def build_sensor_poll_task(interval_ms: int) -> dict:
    """
    Periodic I2C sensor read task. Note: the current task runtime supports the
    adc_periodic source type but not arbitrary I2C polling — this task simply
    schedules a periodic ADC read as a placeholder for the polling cadence.
    For real periodic AHT21/ENS160 reads we still drive them from the agent
    side; this task documents the polling intent.
    """
    task = {
        "task_id":     "sensor_poll",
        "version":     1,
        "description": f"Poll sensors every {interval_ms}ms",
        "sources": [
            {"id": "tick", "type": "adc_periodic",
             "channel": 0, "attenuation": "11db",
             "interval_ms": int(interval_ms)}
        ],
        "actions":    [],
        "conditions": [],
        "safety": {
            "max_pwm_duty": 90.0,
            "safe_state_on_disconnect": [],
        },
    }
    return {"task_definition_json": json.dumps(task)}
