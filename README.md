# PhysAgent

Natural-language hardware control for ESP32 — runs locally, no API keys, no rate limits.

```
You: blink pin 2 every 3 seconds with 500ms on time
You: log 60 sensor readings to today.csv
You: motor on d23 d24 d25 forward at 60 percent
You: open the dashboard
```

PhysAgent has two halves:

| Side | Stack |
|---|---|
| **Firmware** (on the ESP32) | ESP-IDF v5.2, FreeRTOS, 17 MCP tools over WebSocket JSON-RPC, autonomous task runtime with NVS persistence |
| **Agent** (on your laptop) | Python 3.10+ , local Llama 3 8B via Ollama (CUDA optional), three-layer HMI: regex fast-path → constrained JSON intent → deterministic dispatcher, sandboxed host file ops |

---

## Requirements

- **Any OS**: Windows 10+, macOS 12+, or Linux
- **Python**: 3.10 or newer
- **Ollama**: <https://ollama.com> (GPU strongly recommended — runs fine on CPU but slow)
- **ESP32 board** + ESP-IDF v5.2 (only needed if you're rebuilding the firmware)

---

## Quick start

### 1. Install Ollama and pull the model

```bash
# Any OS — see https://ollama.com for native installers
ollama pull llama3-groq-tool-use:8b
```

### 2. Install Python dependencies

```bash
cd agent
pip install -r requirements.txt
```

If you don't have a `requirements.txt`, install directly:
```bash
pip install ollama pydantic openai websockets
```

### 3. Flash the firmware (only first time)

Skip this if your ESP32 already runs PhysAgent firmware.

Detailed steps for each OS are in [PROGRESS.md](PROGRESS.md). Summary:
```bash
cd firmware
idf.py set-target esp32
idf.py -p <PORT> flash
```

Edit your WiFi credentials in `firmware/sdkconfig` before flashing:
```
CONFIG_EXAMPLE_WIFI_SSID="your-ssid"
CONFIG_EXAMPLE_WIFI_PASS="your-password"
```

### 4. Configure the agent

The agent reads the ESP32 address from environment variables — set them once.

| Variable | Default | Notes |
|---|---|---|
| `PHYSAGENT_ESP32_URI` | `ws://10.117.137.33:8765/ws` | replace with your board's IP |
| `PHYSAGENT_OLLAMA_BASE` | `http://localhost:11434/v1` | change if Ollama runs elsewhere |
| `PHYSAGENT_OLLAMA_MODEL` | `llama3-groq-tool-use:8b` | pick any tool-calling model |
| `PHYSAGENT_WORKSPACE` | `~/PhysAgent/workspace` | where host file ops save things |

**Windows PowerShell:**
```powershell
$env:PHYSAGENT_ESP32_URI = "ws://192.168.1.42:8765/ws"
```

**macOS / Linux (bash/zsh):**
```bash
export PHYSAGENT_ESP32_URI="ws://192.168.1.42:8765/ws"
```

### 5. Run the agent

```bash
cd agent
python agent.py        # macOS / Linux  (use `python3` if needed)
python agent.py        # Windows        (or `py -3 agent.py`)
```

---

## What you can say

The first layer is a regex router that handles common commands instantly. Anything
it doesn't recognise goes to a local LLM that emits a structured intent, which a
deterministic Python dispatcher then executes.

### Hardware
- `pin 2 on` / `pin 2 off` / `read pin 4`
- `LED on` / `LED off`
- `read adc 0`
- `read sensors` (AHT21 + ENS160, auto chip-ID)
- `read sensors 10 times` / `give me 20 readings`

### Autonomous tasks (persist across power cycle)
- `blink pin 2 every 1 second`
- `blink pin 2 every 3 seconds with 500ms on time`  (asymmetric)
- `blink pin 4 on for 200ms off for 800ms`
- `now every 3 seconds` (context-aware)
- `motor on d23 d24 d25 forward at 60 percent`
- `slow it down to 30 percent` / `stop the motor`

### Task management
- `list tasks` / `status`
- `pause pin 2` / `resume pin 2`
- `delete all tasks` / `stop blinking pin 2`

### Host file capability (sandboxed to `PHYSAGENT_WORKSPACE`)
- `log 60 sensor readings to today.csv`
- `save this note: "calibration done" to notes.md`
- `read notes.md`
- `list csv files`
- `open the dashboard` / `open https://example.com`
- `where do you save files`

### Conversation
- `hello` / `describe yourself` / `help`

---

## Safety

The host file tools are **scoped to a single workspace directory** (default
`~/PhysAgent/workspace/`). Any attempt to write outside it (via `../` traversal,
absolute paths, symlinks, etc.) is blocked with a `workspace escape` error.

Shell execution is intentionally **not** exposed to the agent. If you want it,
add it yourself in `host_tools.py` — and add a confirmation gate.

---

## Architecture

```
You type natural language
         │
         ▼
Layer 1 — regex fast-path     (handles common commands instantly)
         │   no match?
         ▼
Layer 2 — intent_extractor    (Llama 3 8B → strict JSON, never tool calls)
         │
         ▼
Layer 3 — dispatcher          (deterministic Python, builds all tool calls)
         │
         ▼
ESP32 MCP server over WebSocket  |  Host file ops in sandboxed workspace
```

See [PROGRESS.md](PROGRESS.md) for the development log and
[AGENT_BRAIN_STATE.md](AGENT_BRAIN_STATE.md) for why we picked this architecture.

---

## License

See [LICENSE](LICENSE).
