# PhysAgent — Agent Brain Current State (for brainstorming)

## What this project is
PhysAgent turns natural language into physical hardware control on an ESP32.
You type "blink the LED every 2 seconds" → it actually happens on a real board.

```
You (English) → Agent (Python) → [LLM or rule router] → WebSocket → ESP32 → physical pins
```

---

## 1. The LLM ("the brain")

**Current model:** `llama3-groq-tool-use:8b`
- Runs **locally** via Ollama on an RTX 3060 (6GB VRAM), CUDA accelerated
- 8B parameters, Q4 quantized, ~4.7GB on GPU
- Fine-tuned by Groq specifically for tool/function calling
- No API key, no rate limits, no internet needed
- Inference speed: fast (~1-2s per response on the 3060)

**Why we picked it:** It was the best tool-calling model that fits in 6GB VRAM.
Tried before it:
- `gemini-2.0-flash` / `gemini-1.5-flash` (cloud) → API quota = 0 on user's Google account
- `llama-3.3-70b` via Groq cloud → worked great but free tier = 100K tokens/day, hit limit fast
- `qwen2.5:7b` local → hallucinated tool calls as plain text instead of executing them
- `llama-3.1-8b-instant` via Groq → also rate limited

**How the LLM is wired (OpenAI-compatible API):**
```python
client = OpenAI(base_url="http://localhost:11434/v1", api_key="ollama")
response = client.chat.completions.create(
    model="llama3-groq-tool-use:8b",
    messages=messages,
    tools=TOOLS,              # 17 tool definitions (JSON schema)
    tool_choice="required",   # NOTE: Ollama appears to IGNORE this
    extra_body={"options": {"num_gpu": 99, "num_ctx": 4096}}
)
```

---

## 2. The core problem with the LLM

**The 8B model is unreliable at tool calling.** Observed failures:

1. **Describes instead of executes.** User: "pin 2 on" → model replies
   *"Configure pin 2 as an output and set it high"* as plain text — never calls the tool.
   The LED does not turn on.

2. **`tool_choice="required"` is ignored by Ollama.** Even forcing tool use,
   the model still returns prose.

3. **Generates broken JSON for complex tools.** For `task_deploy` it produced:
   ```
   {"task_id": "blink_pin_2", "actions": ["pio_write","pio_toggle{"level": 0}]...}
   ```
   Malformed — crashed the ESP32 WebSocket connection (1011 internal error).

4. **Refuses multi-step / contextual commands.** "delete both tasks" →
   *"I cannot directly delete tasks since that requires specific task IDs"* even
   though it has the task_delete tool and the IDs are in context.

5. **Loses pronoun/context.** "now every 3 seconds", "do it again", "delete it" →
   the model doesn't connect them to the previous command.

**Conclusion we reached:** an 8B local model is too weak to be the *sole* reasoning
layer for reliable hardware control.

---

## 3. Our current workaround — the hybrid HMI

We built a **deterministic rule-based command router in Python that runs BEFORE the LLM.**
Common commands never touch the model — they're parsed with regex and execute directly.

```python
async def try_direct_command(ws, user_input):
    # regex-match common intents, call ESP32 tools directly, return result
    # returns None if no pattern matched → THEN fall back to the LLM
```

**What the rule router handles (instant, 100% reliable, no LLM):**
- GPIO:    "pin 2 on/off", "LED on/off", "read pin 4"
- ADC:     "read adc 0"
- Sensors: "read sensors", "give me readings" → full AHT21 + ENS160 sequence with
           chip-ID auto-detection, parses temperature/humidity/TVOC/eCO2
- Blink:   "blink pin 2 every 1 second", "blink pin 2 and pin 4 every 2s",
           "now every 3 seconds" (remembers last pin via session _STATE dict)
- Tasks:   "list tasks", "pause pin 2", "resume pin 2", "delete all tasks",
           "stop blinking pin 2", "create both again", "delete it/them"
- State:   "status", "manifest", "help"

**What still falls through to the LLM (complex / novel requests):**
- Motor driver sequences ("motor on D23/D24, PWM D25, run forward 60%")
- Anything not covered by a regex pattern
- Multi-tool reasoning the rules don't anticipate

**Session state** (`_STATE` dict) gives the router memory:
- `last_blink_pins`, `last_tasks`, `period_<pin>`, `i2c_sda`, `i2c_scl`
- This is how "now every 3 seconds" and "create both again" work — Python remembers,
  not the LLM.

---

## 4. The natural-language situation

**Honest assessment:** Most of the "natural language" that works well is actually
**regex pattern matching in Python**, not LLM understanding. We expanded the regex
patterns to cover many phrasings ("delete X", "stop X", "delete all the tasks",
"stop blinking pin 2", etc.), but:

- It's **brittle** — a phrasing we didn't anticipate falls through to the weak LLM
- It's **not scalable** — every new command needs hand-written regex
- The LLM fallback is **unreliable** — when rules miss, the model often fails too

**The fundamental tension:**
- Rule router = reliable but rigid (only what we hardcoded)
- LLM = flexible but unreliable (8B too weak, cloud models rate-limited)

---

## 5. The ESP32 side (what the agent controls)

17 MCP tools exposed over WebSocket JSON-RPC on port 8765:
`gpio_configure, gpio_write, gpio_read, pwm_configure, pwm_set_duty, pwm_stop,
adc_read, manifest_get, i2c_init, i2c_scan, i2c_write, i2c_read,
task_deploy, task_list, task_pause, task_resume, task_delete`

- Tasks run as FreeRTOS tasks on Core 1, persist to NVS (survive power cycle)
- Tasks support periodic toggle (blink), safe-state-on-disconnect
- Manifest reports live hardware state
- Verified working with real sensors (AHT21 temp/humidity, ENS160 air quality)

---

## 6. Constraints / context for brainstorming

- **Hardware:** RTX 3060 6GB VRAM, 16GB RAM. Can run up to ~8B models comfortably,
  maybe 13B quantized at the edge.
- **Goal:** This needs to be a **deliverable** — reliable enough to demo/ship.
- **Preference:** Local (no API costs / rate limits) is strongly preferred, but
  open to hybrid if it solves reliability.
- **Current UX:** Terminal REPL ("You: " prompt). Works but not polished.

---

## 7. Open questions to brainstorm

1. Is the rule-router-first + LLM-fallback architecture the right call, or is there
   a better pattern (e.g. LLM only for intent classification, not tool calling)?
2. Would a different/larger local model (13B? a better-quantized one?) actually
   solve the tool-calling reliability, or is local just not viable for the brain?
3. Should we use the LLM purely to **translate NL → a structured intent** that our
   reliable Python layer then executes? (Constrained generation / grammar?)
4. Is there a cloud model with a genuinely usable free tier for this scale of calls?
5. How do we make natural-language coverage scalable without hand-writing regex
   for every phrasing?
6. Few-shot prompting / better system prompt — could that fix the 8B model's
   "describe instead of execute" problem?
