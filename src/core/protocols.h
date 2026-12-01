// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// protocols.h - routing, redaction and parsing of the Anthropic, OpenAI and Gemini wire formats.
#pragma once

#include "exchange.h"

#include <map>
#include <string>
#include <string_view>

namespace llmtap {

struct Upstreams {
    std::string anthropic = "https://api.anthropic.com";
    std::string openai = "https://api.openai.com";
    std::string gemini = "https://generativelanguage.googleapis.com";
};

struct Route {
    Provider provider = Provider::Other;
    std::string base;    // upstream origin, no trailing slash
    std::string target;  // path + query to request upstream (route prefix removed)
};

// Decide where a request goes. Explicit prefixes win (/anthropic/..., /openai/..., /gemini/...);
// otherwise the provider is recognized from its headers, then from the path.
Route resolve_route(std::string_view target, const Headers& headers, const Upstreams& up);

// "Claude Code", "Codex", "Gemini CLI", "OpenAI SDK"..., or a shortened user agent.
std::string detect_agent(const Headers& headers);

// Copy of the headers with credentials masked (authorization, x-api-key, x-goog-api-key, cookies...).
Headers redact_headers(const Headers& headers);
// Masks key=... query parameters (Gemini API keys can travel in the URL).
std::string redact_target(std::string_view target);
bool is_secret_header(std::string_view name);

RequestInfo parse_request(Provider provider, std::string_view target, std::string_view body);
// body: the full response body (SSE text when streamed, JSON otherwise).
ResponseInfo parse_response(Provider provider, std::string_view content_type, std::string_view body);

// Server-sent events: returns (event name, data) pairs; multi-line data is joined with '\n'.
std::vector<std::pair<std::string, std::string>> parse_sse(std::string_view body);

uint64_t fnv1a(std::string_view s);
std::string lower(std::string_view s);
std::string header_value(const Headers& headers, std::string_view name);

}  // namespace llmtap
