# Changelog

All notable changes to llmtap are documented here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses [Semantic Versioning](https://semver.org/).

## [Unreleased]

### Fixed
- Claude Code's connectivity check (`HEAD /api/hello`, sent without any Anthropic header) was routed to OpenAI and answered 404. Every `/api/...` path, the `anthropic-beta` header and the `claude-cli` user agent now route to Anthropic.
- `HEAD` requests were always marked "client aborted", because a body-less answer never finished its stream.

## [0.1.0] - 2026-12-01

First release.

### Added
- Local reverse proxy on `127.0.0.1`: forwards agent requests to Anthropic, OpenAI and Gemini over HTTPS and streams responses back byte for byte. A client abort cancels the upstream request.
- Protocol parsers for Anthropic Messages, OpenAI Responses and Chat Completions, and Gemini (SSE and JSON), with usage normalized across providers, including cache reads and writes.
- Agent detection: Claude Code, Codex, Gemini CLI, Cursor, Aider and the official SDKs.
- Credential masking (`Authorization`, `x-api-key`, `x-goog-api-key`, cookies, `?key=`) before anything is displayed or saved.
- Desktop app (Dear ImGui + GLFW + OpenGL 3):
  - live call list with totals per agent;
  - overview with timing, a token and cost breakdown, the prompt cache hit rate, and what fills the prompt;
  - diff against the previous call of the same agent;
  - conversation, response, tools and raw views.
- Sessions saved and reloaded as JSON Lines, and opened by drag and drop.
- Headless `llmtap-cli` with one line per call, `--log` and `--summary`.
- Editable price table with Anthropic list prices built in. Other providers are added through `prices.json`.
- `--demo` and `--screenshot` modes, used for the docs and the CI's headless UI test.
- `--version`, plus version, author and copyright embedded in the Windows executables.
- 106 tests, including end-to-end tests against a fake streaming upstream, and CI on Windows, macOS and Linux.

[Unreleased]: https://github.com/Chokricheikh/llmtap/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/Chokricheikh/llmtap/releases/tag/v0.1.0
