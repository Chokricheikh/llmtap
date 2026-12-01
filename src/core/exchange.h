// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// exchange.h - one captured request/response between an AI agent and an LLM API, and the store holding them.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace llmtap {

enum class Provider { Anthropic, OpenAI, Gemini, Other };
const char* provider_name(Provider p);

using Headers = std::vector<std::pair<std::string, std::string>>;

// Token usage, normalized across providers:
//   input        = input tokens billed at the normal rate (cached tokens excluded)
//   cache_read   = input tokens served from the prompt cache
//   cache_write  = input tokens written to the cache (5-minute + 1-hour)
struct Usage {
    int64_t input = -1;
    int64_t output = -1;
    int64_t cache_read = 0;
    int64_t cache_write_5m = 0;
    int64_t cache_write_1h = 0;
    int64_t reasoning = 0;  // part of output, when the provider reports it
    bool known() const { return input >= 0 || output >= 0; }
    int64_t total_input() const { return (input > 0 ? input : 0) + cache_read + cache_write_5m + cache_write_1h; }
};

struct ToolCall {
    std::string id;
    std::string name;
    std::string input;  // JSON text
};

struct MessageInfo {
    std::string role;
    std::string text;       // concatenated text content (may be long)
    size_t chars = 0;       // size of the whole message as JSON
    int tool_uses = 0;
    int tool_results = 0;
    int images = 0;
    uint64_t hash = 0;      // to diff consecutive requests
};

struct RequestInfo {
    std::string model;
    bool stream = false;
    int64_t max_tokens = 0;
    std::string system;
    size_t system_chars = 0;
    size_t tools_chars = 0;
    size_t messages_chars = 0;
    std::vector<std::string> tool_names;
    std::vector<MessageInfo> messages;
};

struct ResponseInfo {
    std::string model;
    std::string text;
    std::string thinking;
    std::vector<ToolCall> tool_calls;
    std::string stop_reason;
    std::string error;
    Usage usage;
};

struct Exchange {
    uint64_t id = 0;
    std::chrono::system_clock::time_point started{};
    double ttfb_ms = -1;   // time to first response byte
    double total_ms = -1;
    std::string agent;     // "Claude Code", "Codex", "Gemini CLI", or the user agent
    Provider provider = Provider::Other;
    std::string method;
    std::string target;        // path + query as received
    std::string upstream_url;
    Headers request_headers;   // secrets redacted
    Headers response_headers;
    std::string request_body;
    std::string response_body;
    int status = 0;
    bool done = false;
    bool client_aborted = false;
    std::string transport_error;
    RequestInfo request;
    ResponseInfo response;
    double cost_usd = -1;  // -1 = unknown price
    uint64_t version = 0;  // bumped on every change
};

// Small, cheap-to-copy view for lists.
struct ExchangeSummary {
    uint64_t id = 0;
    std::chrono::system_clock::time_point started{};
    std::string agent, model, target;
    Provider provider = Provider::Other;
    int status = 0;
    bool done = false;
    Usage usage;
    double cost_usd = -1;
    double ttfb_ms = -1, total_ms = -1;
    size_t tool_calls = 0;
    std::string error;
    uint64_t version = 0;
};

class Store {
public:
    uint64_t add(Exchange e);                                  // assigns the id
    void mutate(uint64_t id, const std::function<void(Exchange&)>& fn);
    std::optional<Exchange> get(uint64_t id) const;            // deep copy
    std::vector<ExchangeSummary> summaries() const;
    uint64_t version_of(uint64_t id) const;
    size_t size() const;
    void clear();
    std::vector<Exchange> all() const;                         // deep copies (export)
    void set_on_done(std::function<void(const Exchange&)> cb);  // called (outside the lock) when an exchange completes

private:
    mutable std::mutex mu_;
    std::vector<std::shared_ptr<Exchange>> items_;
    uint64_t next_id_ = 1;
    std::function<void(const Exchange&)> on_done_;
};

}  // namespace llmtap
