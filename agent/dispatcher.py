"""
Layer 3 — Intent dispatcher.

Takes the parsed intent dict from intent_extractor and the WebSocket connection,
and executes the correct sequence of ESP32 MCP tool calls. The LLM is not
involved here at all — only deterministic Python.
"""
import asyncio
import json

# Re-use the existing helpers from agent.py
from agent          import mcp_call, identify_i2c_devices, _STATE
from task_builders  import build_blink_task, build_motor_task
from host_tools     import (
    host_save_csv, host_save_json, host_save_text,
    host_read_file, host_list_files, host_open, host_workspace_info,
    WorkspaceError,
)
from datetime       import datetime


# ── small response helpers ─────────────────────────────────────────────────────

def _fmt_manifest(m: dict) -> str:
    dev = m.get("device", {})
    return (
        f"Device {dev.get('id','?')}  heap={dev.get('free_heap_bytes','?')}B  "
        f"wifi={dev.get('wifi_ssid','?')}\n"
        f"GPIO:  {m.get('configured_gpio', [])}\n"
        f"PWM:   {m.get('configured_pwm',  [])}\n"
        f"ADC:   {m.get('configured_adc',  [])}\n"
        f"I2C:   {m.get('i2c',             [])}\n"
        f"Tasks: {m.get('running_tasks',   [])}"
    )


# ── Single AHT21 + ENS160 read cycle ───────────────────────────────────────────

async def _read_sensors_once(ws, devs: list) -> list:
    """
    Perform one full read of AHT21 + ENS160 (if present on the bus) and
    return a list of human-readable lines. Bus must already be initialised.
    """
    lines = []

    # AHT21 @ 0x38
    if "0x38" in devs:
        await mcp_call(ws, "i2c_write", {"address": 56, "data": [190, 8, 0]})
        await mcp_call(ws, "i2c_write", {"address": 56, "data": [172, 51, 0]})
        await asyncio.sleep(0.1)
        r = await mcp_call(ws, "i2c_read", {"address": 56, "length": 6})
        b = r.get("bytes", [0] * 6)
        if len(b) == 6 and not (b[0] & 0x80):
            h_raw = (b[1] << 12) | (b[2] << 4) | (b[3] >> 4)
            t_raw = ((b[3] & 0xF) << 16) | (b[4] << 8) | b[5]
            humidity    = h_raw / 1048576 * 100
            temperature = t_raw / 1048576 * 200 - 50
            lines.append(f"AHT21:  {temperature:.1f}°C  {humidity:.1f}%RH")
        else:
            lines.append(f"AHT21:  busy/bad data {b}")

    # ENS160 @ 0x53
    if "0x53" in devs:
        await mcp_call(ws, "i2c_write", {"address": 83, "data": [16, 2]})
        await asyncio.sleep(0.05)
        await mcp_call(ws, "i2c_write", {"address": 83, "data": [33]})
        aqi  = await mcp_call(ws, "i2c_read", {"address": 83, "length": 1})
        await mcp_call(ws, "i2c_write", {"address": 83, "data": [34]})
        tvoc = await mcp_call(ws, "i2c_read", {"address": 83, "length": 2})
        await mcp_call(ws, "i2c_write", {"address": 83, "data": [36]})
        eco2 = await mcp_call(ws, "i2c_read", {"address": 83, "length": 2})
        ab = aqi.get("bytes",  [0])
        tb = tvoc.get("bytes", [0, 0])
        eb = eco2.get("bytes", [0, 0])
        lines.append(f"ENS160: AQI={ab[0]}  TVOC={tb[0]+tb[1]*256}ppb  "
                     f"eCO2={eb[0]+eb[1]*256}ppm")

    return lines


# ── Main dispatch entry ────────────────────────────────────────────────────────

async def dispatch(ws, intent: dict) -> str:
    """
    Execute the intent against the ESP32. Returns a human-readable result string.
    Always returns a string; never raises.
    """
    if not isinstance(intent, dict):
        return "I did not understand that. Try rephrasing."

    action = intent.get("action", "unknown")

    # ── gpio_set ──────────────────────────────────────────────────────────────
    if action == "gpio_set":
        pins  = intent.get("pins", [])
        level = int(intent.get("level", 0))
        if not pins:
            return "gpio_set: no pins specified."
        results = []
        for p in pins:
            p = int(p)
            await mcp_call(ws, "gpio_configure",
                           {"pin": p, "mode": "OUTPUT", "pull": "NONE"})
            r = await mcp_call(ws, "gpio_write", {"pin": p, "level": level})
            results.append(f"pin {p}={'HIGH' if level else 'LOW'} "
                           f"{'✓' if r.get('success') else '✗'}")
        _STATE["last_pins"] = [int(p) for p in pins]
        return " | ".join(results)

    # ── gpio_read ─────────────────────────────────────────────────────────────
    if action == "gpio_read":
        pins = intent.get("pins", [])
        if not pins:
            return "gpio_read: no pins specified."
        results = []
        for p in pins:
            p = int(p)
            await mcp_call(ws, "gpio_configure",
                           {"pin": p, "mode": "INPUT", "pull": "NONE"})
            r = await mcp_call(ws, "gpio_read", {"pin": p})
            results.append(f"pin {p} = {r.get('level')}")
        _STATE["last_pins"] = [int(p) for p in pins]
        return " | ".join(results)

    # ── gpio_watch / gpio_events / gpio_unwatch ──────────────────────────────
    if action == "gpio_watch":
        pins = intent.get("pins", [])
        edge = (intent.get("edge") or "BOTH").upper()
        if edge not in ("RISING", "FALLING", "BOTH"):
            edge = "BOTH"
        if not pins:
            return "gpio_watch: no pins specified."
        results = []
        for p in pins:
            p = int(p)
            # Pin must be configured as INPUT with sensible pull for buttons
            await mcp_call(ws, "gpio_configure",
                           {"pin": p, "mode": "INPUT", "pull": "UP"})
            r = await mcp_call(ws, "gpio_watch", {"pin": p, "edge": edge})
            results.append(f"pin {p} {edge} {'✓' if r.get('success') else '✗'}")
        _STATE["last_pins"]     = [int(p) for p in pins]
        _STATE["watched_pins"]  = list(set(_STATE.get("watched_pins", []) + [int(p) for p in pins]))
        return "Watching: " + " | ".join(results)

    if action == "gpio_events":
        pins = intent.get("pins") or _STATE.get("watched_pins") or []
        if not pins:
            return "No pins are being watched. Use 'watch pin N' first."
        out_lines = []
        for p in pins:
            r = await mcp_call(ws, "gpio_events", {"pin": int(p)})
            events = r.get("events", [])
            if not events:
                out_lines.append(f"pin {p}: no events")
            else:
                out_lines.append(f"pin {p}: {len(events)} event(s)")
                for e in events[-10:]:   # show at most last 10
                    out_lines.append(f"  t={e['timestamp_ms']}ms  level={e['level']}")
        return "\n".join(out_lines)

    if action == "gpio_unwatch":
        pins = intent.get("pins", []) or _STATE.get("watched_pins", [])
        if not pins:
            return "gpio_unwatch: no pins to stop watching."
        results = []
        for p in pins:
            r = await mcp_call(ws, "gpio_unwatch", {"pin": int(p)})
            results.append(f"pin {p} {'✓' if r.get('success') else '✗'}")
        _STATE["watched_pins"] = [x for x in _STATE.get("watched_pins", []) if x not in [int(p) for p in pins]]
        return "Unwatched: " + " | ".join(results)

    # ── adc_read ──────────────────────────────────────────────────────────────
    if action == "adc_read":
        pins = intent.get("pins", [])
        if not pins:
            return "adc_read: no channel specified."
        ch = int(pins[0])
        r  = await mcp_call(ws, "adc_read",
                            {"channel": ch, "attenuation": "11db"})
        return f"ADC ch{ch} = {r.get('millivolts')}mV (raw {r.get('raw')})"

    # ── read_sensors (optionally repeated N times) ──────────────────────────
    # ── NeoPixel (WS2812B / SK6812) ──────────────────────────────────────────
    if action == "neopixel_configure":
        pin   = int(intent.get("pin", 0))
        count = int(intent.get("count", 0))
        model = intent.get("model", "ws2812")
        if pin <= 0 or count <= 0:
            return "neopixel_configure: need pin and count."
        r = await mcp_call(ws, "neopixel_configure",
                            {"pin": pin, "count": count, "model": model})
        if r.get("success"):
            _STATE["neopixel_pin"]   = pin
            _STATE["neopixel_count"] = count
            return (f"NeoPixel: {count} {model.upper()} pixels on pin {pin} "
                    f"(brightness {r.get('brightness', 100)}%)")
        return f"neopixel_configure: {r.get('error','failed')}"

    if action == "neopixel_set":
        i = int(intent.get("index", 0))
        rgb = (int(intent.get("r", 0)),
               int(intent.get("g", 0)),
               int(intent.get("b", 0)))
        r = await mcp_call(ws, "neopixel_set_pixel",
                            {"index": i, "r": rgb[0], "g": rgb[1], "b": rgb[2]})
        if r.get("success"):
            return f"Pixel {i} = RGB{rgb}"
        return f"neopixel_set: {r.get('error','failed')}"

    if action == "neopixel_fill":
        rgb = (int(intent.get("r", 0)),
               int(intent.get("g", 0)),
               int(intent.get("b", 0)))
        r = await mcp_call(ws, "neopixel_fill",
                            {"r": rgb[0], "g": rgb[1], "b": rgb[2]})
        if r.get("success"):
            return f"Strip filled RGB{rgb}"
        return f"neopixel_fill: {r.get('error','failed')}"

    if action == "neopixel_clear":
        r = await mcp_call(ws, "neopixel_clear", {})
        return "Strip cleared." if r.get("success") else f"clear: {r.get('error','failed')}"

    if action == "neopixel_bright":
        pct = max(0, min(100, int(intent.get("percent", 100))))
        r = await mcp_call(ws, "neopixel_brightness", {"percent": pct})
        return f"Brightness → {pct}%" if r.get("success") else f"bright: {r.get('error','failed')}"

    if action == "read_sensors":
        sda = _STATE.get("i2c_sda", 21)
        scl = _STATE.get("i2c_scl", 22)
        count = max(1, int(intent.get("count", 1)))

        # One-time bus init + identification — these don't change between reads
        await mcp_call(ws, "i2c_init", {"sda_pin": sda, "scl_pin": scl})
        scan = await mcp_call(ws, "i2c_scan", {})
        devs = scan.get("devices", [])
        identified = await identify_i2c_devices(ws, devs)
        header = (f"I2C SDA={sda} SCL={scl}  detected: "
                  + ", ".join(f"{a}={n}" for a, n in identified.items()))

        # For a single reading, return inline as before; for many, stream
        # to stdout and return a summary so the REPL stays responsive.
        if count == 1:
            lines = [header]
            lines.extend(await _read_sensors_once(ws, devs))
            return "\n".join(lines)

        print(header)
        all_results = []
        for i in range(count):
            print(f"  reading {i+1}/{count}:")
            results = await _read_sensors_once(ws, devs)
            for line in results:
                print(f"    {line}")
            all_results.append(results)
            if i < count - 1:
                await asyncio.sleep(1.0)
        return f"Completed {count} sensor reading(s)."

    # ── blink ─────────────────────────────────────────────────────────────────
    if action == "blink":
        pins = intent.get("pins", [])
        if not pins and _STATE.get("last_pins"):
            pins = _STATE["last_pins"]
        if not pins:
            return "blink: no pins specified."
        period_ms = int(intent.get("period_ms", 1000))
        on_ms     = intent.get("on_ms")
        off_ms    = intent.get("off_ms")
        # Derive the missing half when only one is given
        if on_ms is not None and off_ms is None:
            off_ms = max(1, period_ms - int(on_ms))
        elif off_ms is not None and on_ms is None:
            on_ms  = max(1, period_ms - int(off_ms))

        # Configure pins
        for p in pins:
            await mcp_call(ws, "gpio_configure",
                           {"pin": int(p), "mode": "OUTPUT", "pull": "NONE"})

        # Redeploy: delete BOTH naming conventions on this pin
        deploys = build_blink_task(pins, period_ms,
                                     on_ms=on_ms, off_ms=off_ms)
        results = []
        for i, p in enumerate(pins):
            tid = f"pin_{int(p)}"
            await mcp_call(ws, "task_delete", {"task_id": tid})
            await mcp_call(ws, "task_delete", {"task_id": f"blink_pin_{int(p)}"})
            await asyncio.sleep(0.08)
            r = await mcp_call(ws, "task_deploy", deploys[i])
            results.append(f"{tid} {'✓' if r.get('success') else '✗'}")

        _STATE["last_pins"]      = [int(p) for p in pins]
        _STATE["last_period_ms"] = period_ms
        _STATE["last_on_ms"]     = on_ms
        _STATE["last_off_ms"]    = off_ms
        _STATE["last_tasks"]     = [f"pin_{int(p)}" for p in pins]

        if on_ms is not None or off_ms is not None:
            return (f"Blinking pin(s) {pins} on={on_ms}ms off={off_ms}ms "
                    f"(asymmetric): " + ", ".join(results))
        return (f"Blinking pin(s) {pins} every {period_ms}ms "
                f"(concurrent, survives reboot): " + ", ".join(results))

    # ── motor_run ─────────────────────────────────────────────────────────────
    if action == "motor_run":
        pins = intent.get("pins", [])
        if (not pins or len(pins) < 3) and _STATE.get("last_motor_pins"):
            pins = _STATE["last_motor_pins"]
        if not pins or len(pins) < 3:
            return ("motor_run: need 3 pins [dirA, dirB, pwmPin] — "
                    "say e.g. 'motor on d23 d24 pwm d25 forward 60'.")

        direction    = intent.get("direction", "forward")
        duty_percent = float(intent.get("duty_percent", 0.0))
        a, b, pwm_pin = int(pins[0]), int(pins[1]), int(pins[2])

        # Immediate hardware actions
        await mcp_call(ws, "gpio_configure",
                       {"pin": a, "mode": "OUTPUT", "pull": "NONE"})
        await mcp_call(ws, "gpio_configure",
                       {"pin": b, "mode": "OUTPUT", "pull": "NONE"})
        await mcp_call(ws, "pwm_configure",
                       {"channel": 0, "pin": pwm_pin,
                        "freq_hz": 20000, "resolution_bits": 10})
        fwd = direction.lower() == "forward"
        await mcp_call(ws, "gpio_write", {"pin": a, "level": 1 if fwd else 0})
        await mcp_call(ws, "gpio_write", {"pin": b, "level": 0 if fwd else 1})
        await mcp_call(ws, "pwm_set_duty",
                       {"channel": 0, "duty_percent": duty_percent})

        # Persist as a task so safe-state-on-disconnect protects the motor
        await mcp_call(ws, "task_delete", {"task_id": "motor_0"})
        await asyncio.sleep(0.05)
        await mcp_call(ws, "task_deploy",
                       build_motor_task(pins, direction, duty_percent))

        _STATE["last_motor_pins"]      = [a, b, pwm_pin]
        _STATE["last_motor_direction"] = direction
        _STATE["last_motor_duty"]      = duty_percent
        _STATE["last_pins"]            = [a, b, pwm_pin]
        _STATE["last_tasks"]           = ["motor_0"]
        return (f"Motor {direction} on pins A={a} B={b} PWM={pwm_pin} at "
                f"{duty_percent:.1f}% (deployed with safe-state).")

    # ── list_tasks ────────────────────────────────────────────────────────────
    if action == "list_tasks":
        r = await mcp_call(ws, "task_list", {})
        tasks = r.get("tasks", [])
        if not tasks:
            return "No tasks running."
        lines = [f"  • {t['task_id']}: {t['description']} [{t['status']}]"
                 for t in tasks]
        return f"{len(tasks)} task(s) running:\n" + "\n".join(lines)

    # ── pause_task ────────────────────────────────────────────────────────────
    if action == "pause_task":
        tid = intent.get("target_task")
        if not tid:
            return "pause_task: no task_id."
        r = await mcp_call(ws, "task_pause", {"task_id": tid})
        return f"Paused {tid}: {'✓' if r.get('success') else '✗'}"

    # ── resume_task ───────────────────────────────────────────────────────────
    if action == "resume_task":
        tid = intent.get("target_task")
        if not tid:
            return "resume_task: no task_id."
        r = await mcp_call(ws, "task_resume", {"task_id": tid})
        return f"Resumed {tid}: {'✓' if r.get('success') else '✗'}"

    # ── delete_task ───────────────────────────────────────────────────────────
    if action == "delete_task":
        tid = intent.get("target_task")
        if tid == "all" or tid is None and _STATE.get("last_tasks"):
            if tid == "all":
                r = await mcp_call(ws, "task_list", {})
                ids = [t["task_id"] for t in r.get("tasks", [])]
            else:
                ids = _STATE.get("last_tasks", [])
            if not ids:
                return "No tasks to delete."
            results = []
            for x in ids:
                rr = await mcp_call(ws, "task_delete", {"task_id": x})
                results.append(f"{x} {'✓' if rr.get('success') else '✗'}")
                await asyncio.sleep(0.05)
            return "Deleted: " + ", ".join(results)
        if not tid:
            return "delete_task: no task_id."
        r = await mcp_call(ws, "task_delete", {"task_id": tid})
        return f"Deleted {tid}: {'✓' if r.get('success') else '✗'}"

    # ── status ────────────────────────────────────────────────────────────────
    if action == "status":
        m = await mcp_call(ws, "manifest_get", {})
        return _fmt_manifest(m)

    # ── host_info ─────────────────────────────────────────────────────────────
    if action == "host_info":
        info = host_workspace_info()
        return (f"Workspace: {info['workspace']}\n"
                f"Platform:  {info['platform']}\n"
                f"Home:      {info['home']}")

    # ── host_save (csv / json / text) ─────────────────────────────────────────
    if action == "host_save":
        fname  = intent.get("filename")
        fmt    = (intent.get("format") or "text").lower()
        data   = intent.get("content")
        append = bool(intent.get("append", False))
        if not fname:
            return "host_save: filename required."
        try:
            if fmt == "csv":
                if not isinstance(data, dict):
                    return "host_save csv: content must be {headers,rows}."
                r = host_save_csv(fname,
                                  data.get("headers", []),
                                  data.get("rows",    []))
            elif fmt == "json":
                r = host_save_json(fname, data if data is not None else {})
            else:
                r = host_save_text(fname, str(data or ""), append=append)
            return f"Saved → {r['path']} ({r.get('bytes','?')} bytes)"
        except WorkspaceError as e:
            return f"host_save blocked: {e}"

    # ── host_read ─────────────────────────────────────────────────────────────
    if action == "host_read":
        fname = intent.get("filename")
        if not fname:
            return "host_read: filename required."
        try:
            r = host_read_file(fname)
        except WorkspaceError as e:
            return f"host_read blocked: {e}"
        if not r.get("success"):
            return r.get("error", "read failed")
        return f"--- {r['path']} ({r['bytes']} bytes) ---\n{r['content']}"

    # ── host_list ─────────────────────────────────────────────────────────────
    if action == "host_list":
        pattern = intent.get("pattern") or "**/*"
        try:
            r = host_list_files(pattern)
        except WorkspaceError as e:
            return f"host_list blocked: {e}"
        if r["count"] == 0:
            return f"No files matching {pattern} in {r['workspace']}"
        lines = [f"{r['count']} file(s) in {r['workspace']}:"]
        for f in r["files"]:
            lines.append(f"  {f['path']}  ({f['bytes']} bytes)")
        return "\n".join(lines)

    # ── host_open ─────────────────────────────────────────────────────────────
    if action == "host_open":
        target = intent.get("target")
        if not target:
            return "host_open: target required."
        try:
            r = host_open(target)
        except WorkspaceError as e:
            return f"host_open blocked: {e}"
        if not r.get("success"):
            return r.get("error", "open failed")
        return f"Opened {r['kind']}: {r['opened']}"

    # ── log_sensors (read N times AND append to CSV) ─────────────────────────
    if action == "log_sensors":
        fname = intent.get("filename") or "sensors.csv"
        count = max(1, int(intent.get("count", 1)))
        sda   = _STATE.get("i2c_sda", 21)
        scl   = _STATE.get("i2c_scl", 22)

        await mcp_call(ws, "i2c_init", {"sda_pin": sda, "scl_pin": scl})
        scan = await mcp_call(ws, "i2c_scan", {})
        devs = scan.get("devices", [])

        headers = ["timestamp", "temp_c", "humidity_pct",
                    "aqi", "tvoc_ppb", "eco2_ppm"]
        rows = []
        print(f"Logging {count} reading(s) to workspace/{fname} ...")
        for i in range(count):
            lines = await _read_sensors_once(ws, devs)
            ts = datetime.now().isoformat(timespec="seconds")
            row = [ts, "", "", "", "", ""]
            for line in lines:
                if line.startswith("AHT21:"):
                    # AHT21:  33.4°C  62.1%RH
                    parts = line.replace("°C", "").replace("%RH", "").split()
                    try:
                        row[1] = parts[1]; row[2] = parts[2]
                    except Exception:
                        pass
                elif line.startswith("ENS160:"):
                    # ENS160: AQI=2  TVOC=148ppb  eCO2=612ppm
                    for tok in line.split():
                        if   tok.startswith("AQI="):  row[3] = tok.split("=")[1]
                        elif tok.startswith("TVOC="): row[4] = tok.split("=")[1].removesuffix("ppb")
                        elif tok.startswith("eCO2="): row[5] = tok.split("=")[1].removesuffix("ppm")
            rows.append(row)
            print(f"  {i+1}/{count}: " + " | ".join(lines))
            if i < count - 1:
                await asyncio.sleep(1.0)
        try:
            r = host_save_csv(fname, headers, rows)
        except WorkspaceError as e:
            return f"log_sensors blocked: {e}"
        return (f"Logged {count} reading(s) → {r['path']}")

    # ── unknown / fallback → conversational chat ─────────────────────────────
    # Keep raw user_input in intent so we can chat back naturally.
    from intent_extractor import chat_reply
    user_text = intent.get("_raw") or "hello"
    return chat_reply(user_text)
