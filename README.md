<div align="center">

# llmtap

[![build](https://github.com/Chokricheikh/llmtap/actions/workflows/build.yml/badge.svg)](https://github.com/Chokricheikh/llmtap/actions)

**See exactly what your AI coding agents send to the model, live.**

A native desktop app (C++, Dear ImGui) that sits between your agent and the LLM API, and shows every request: prompts, tool calls, tokens, cache hits and cost. It runs 100% locally, as one small executable.

Claude Code · Codex · Gemini CLI · any Anthropic / OpenAI / Gemini client

![llmtap overview](assets/screenshot-overview.png)

</div>

---

## Why

Coding agents send dozens of large requests per task, and you never see them. Questions like these have no answer:
- *Why did that simple task cost $2?*
- *Why is it so slow?*
- *What is actually in the 40,000-token system prompt?*
- *Is the prompt cache working?*
- *Which MCP tools am I paying to send on every call?*

**llmtap shows you.** Point your agent at it, keep working as usual, and watch each request appear with its full content and cost.

## Use it in 30 seconds

1. Start **llmtap**. It listens on `http://127.0.0.1:8788`.
2. Start your agent with its base URL pointing to llmtap:
   ```bash
   # Claude Code (works with an API key or a subscription login)
   ANTHROPIC_BASE_URL=http://127.0.0.1:8788 claude

   # Codex / OpenAI SDKs (API key)
   OPENAI_BASE_URL=http://127.0.0.1:8788/v1 codex

   # Gemini CLI
   GOOGLE_GEMINI_BASE_URL=http://127.0.0.1:8788 gemini
   ```
   On Windows PowerShell: `$env:ANTHROPIC_BASE_URL="http://127.0.0.1:8788"; claude`
3. Use your agent normally. Every call shows up in llmtap, **while it streams**.

The agent behaves exactly as before: llmtap forwards each request unchanged to the real API, using your own key or login, and streams the answer back byte for byte.

## What you see

**Every call**: agent, model, status, input / cache read / cache write / output tokens, tool calls, estimated cost, time to first byte and total time, plus running totals per agent.

**What fills the prompt**: system prompt, tool definitions, conversation history and *what's new in this call*, side by side. llmtap compares each request with the previous one from the same agent, so you see the context grow turn by turn and spot what keeps getting re-sent.

**The conversation**: every message the agent sent, with tool calls and tool results (long outputs folded), new messages highlighted.

![llmtap conversation](assets/screenshot-conversation.png)

**The response**: text, reasoning (when the API returns it), and tool calls with their arguments, rebuilt from the stream.

**Tools**: which tools are offered on every call, how many tokens their definitions cost, and which ones were actually used.

**Raw**: request and response bodies and headers, copyable, with credentials masked.

**Sessions**: save a session to a `.jsonl` file and reopen it later (or drop it on the window) to compare runs or share a trace without sharing your keys.

## Supported APIs

| Provider | Endpoints | Streaming | Usage and cache |
|---|---|---|---|
| Anthropic | Messages (`/v1/messages`) | ✓ SSE | input, cache read, cache write 5 min / 1 h, output |
| OpenAI | Responses (`/v1/responses`, used by Codex) and Chat Completions | ✓ SSE | input, cached, output, reasoning |
| Google Gemini | `generateContent` / `streamGenerateContent` | ✓ SSE and JSON arrays | prompt, cached, output, thoughts |

The provider is detected automatically from headers and paths. Other clients can use explicit prefixes: `http://127.0.0.1:8788/anthropic`, `/openai` or `/gemini`.

**Costs** use Anthropic's published list prices for Claude models (editable). For other providers, add your rates to `prices.json` (the **Prices** button shows where it lives): `[{"model": "gpt-5.1", "input": 1.25, "output": 10, "cache_read": 0.125}]`. llmtap never shows a made-up price: models without a price simply show `-`.

## Privacy and security

- **Local only.** llmtap listens on `127.0.0.1` and talks only to the API your agent was already calling. There is no account and no telemetry.
- **Keys are never stored.** `Authorization`, `x-api-key`, `x-goog-api-key`, cookies and `?key=` URL parameters are masked before anything is displayed or saved.
- **Nothing hits the disk unless you click Save.** Session files contain prompts and responses (your code!), so treat them like source code.

## How it works

```
agent ──HTTP──▶ llmtap (127.0.0.1:8788) ──HTTPS──▶ api.anthropic.com / api.openai.com / googleapis
      ◀─stream─                         ◀─stream─
                       │
                       └─▶ parse (SSE / JSON) ─▶ tokens, tools, cost ─▶ UI
```

- A **cpp-httplib** server receives the agent's request. **libcurl** forwards it over HTTPS (with the native Windows TLS stack on Windows, so there is no OpenSSL to ship), and each chunk is passed back to the agent as soon as it arrives.
- The upstream is asked for an uncompressed stream, so llmtap can read it. If the agent hangs up, the upstream request is cancelled too.
- The UI is **Dear ImGui** on GLFW + OpenGL 3: instant startup, tiny binary, smooth with thousands of calls.

There is also a headless **`llmtap-cli`** that prints one line per call and can record a session:

```
$ llmtap-cli --log session.jsonl
10:15:49  Claude Code  claude-opus-5-5  200  in 6 (+20.3k cached, 180 written)  out 142  tools 1  $0.0078  3.9s
$ llmtap-cli --summary session.jsonl
```

## Tested

- **106 automated tests**: parsers on real-world stream samples from all three providers, routing, redaction, pricing, and the proxy end to end against a local fake API. The end-to-end tests check that streaming is passed through chunk by chunk, that upstream errors (429 with `retry-after`) pass through untouched, that an unreachable upstream returns a 502, that a client abort cancels the upstream request, and that sessions save and reload.
- **Real HTTPS** to `api.anthropic.com`, `api.openai.com` and `generativelanguage.googleapis.com` through the proxy, and live traffic shown in the app.
- CI builds and tests on **Windows, macOS and Linux**, and renders the UI headless on Linux.

Not yet tested by me end to end with a paid Claude Code / Codex / Gemini CLI session. If you try it, please report what you see!

## Build from source

Requirements: CMake 3.20+, a C++20 compiler (MSVC 2022+, GCC 11+, Clang 14+). Dependencies are fetched and pinned automatically (Dear ImGui 1.93.0, GLFW 3.5.1, cpp-httplib 0.66.0, nlohmann/json 3.12.0, libcurl 8.23.0 on Windows).

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
./build/llmtap            # Windows: build\Release\llmtap.exe
```

- **Linux** also needs `libcurl4-openssl-dev xorg-dev libgl1-mesa-dev` (add `-DGLFW_BUILD_WAYLAND=OFF` if you don't have the Wayland headers).
- **macOS** uses the system libcurl.

Try the UI without an agent: `llmtap --demo`.

## Roadmap

- Replay and edit a request
- Export to OpenTelemetry / Langfuse
- MCP traffic inspection
- Signed installers for Windows and macOS

## Also by the same author

[done-gate](https://github.com/Chokricheikh/done-gate) · [cpp-kit](https://github.com/Chokricheikh/cpp-kit) · [perf-gate](https://github.com/Chokricheikh/perf-gate) · [token-doctor](https://github.com/Chokricheikh/token-doctor) · [ai-cpp-kit](https://github.com/Chokricheikh/ai-cpp-kit)

## License

MIT
