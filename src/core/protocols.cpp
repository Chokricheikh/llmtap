// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// protocols.cpp - everything provider-specific lives here:
//   - routing: explicit /anthropic|/openai|/gemini prefixes, then headers, then paths;
//   - redaction of credentials in headers and URLs;
//   - request parsing (system prompt, tools, messages, sizes);
//   - response parsing for streamed (SSE) and plain JSON bodies.
// Token usage is normalized so the UI never needs to know the provider: `input` excludes cached
// tokens everywhere (OpenAI and Gemini report cached tokens inside their input total, Anthropic
// reports them separately).

#include "protocols.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>

using nlohmann::json;

namespace llmtap {

// ---------------------------------------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------------------------------------

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string header_value(const Headers& headers, std::string_view name) {
    const std::string n = lower(name);
    for (const auto& [k, v] : headers)
        if (lower(k) == n) return v;
    return {};
}

uint64_t fnv1a(std::string_view s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

static bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

static std::string trim_slash(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

static int64_t num(const json& j, const char* key) {
    if (!j.is_object()) return 0;
    auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return 0;
    return it->get<int64_t>();
}

static bool has_num(const json& j, const char* key) {
    return j.is_object() && j.contains(key) && j.at(key).is_number();
}

static std::string str(const json& j, const char* key) {
    if (!j.is_object()) return {};
    auto it = j.find(key);
    if (it == j.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    return {};
}

// ---------------------------------------------------------------------------------------------------------
// routing, agent, redaction
// ---------------------------------------------------------------------------------------------------------

Route resolve_route(std::string_view target, const Headers& headers, const Upstreams& up) {
    Route r;
    struct Prefix { std::string_view p; Provider prov; const std::string* base; };
    const Prefix prefixes[] = {{"/anthropic", Provider::Anthropic, &up.anthropic},
                               {"/openai", Provider::OpenAI, &up.openai},
                               {"/gemini", Provider::Gemini, &up.gemini}};
    for (const auto& pf : prefixes) {
        if (starts_with(target, pf.p) && (target.size() == pf.p.size() || target[pf.p.size()] == '/' || target[pf.p.size()] == '?')) {
            r.provider = pf.prov;
            r.base = trim_slash(*pf.base);
            r.target = std::string(target.substr(pf.p.size()));
            if (r.target.empty() || r.target[0] != '/') r.target = "/" + r.target;
            return r;
        }
    }
    r.target = std::string(target);
    const std::string path = lower(target.substr(0, target.find('?')));
    // Claude Code also calls non-model endpoints on its base URL, such as the HEAD /api/hello
    // connectivity check and other /api/... routes. These carry no Anthropic header, so match them
    // by path or by the claude-cli user agent. OpenAI and Gemini clients never use /api/.
    const std::string agent = lower(header_value(headers, "user-agent"));
    if (!header_value(headers, "anthropic-version").empty() || !header_value(headers, "anthropic-beta").empty() ||
        !header_value(headers, "x-api-key").empty() || starts_with(path, "/v1/messages") ||
        starts_with(path, "/v1/complete") || starts_with(path, "/api/") ||
        agent.find("claude-cli") != std::string::npos) {
        r.provider = Provider::Anthropic;
        r.base = trim_slash(up.anthropic);
    } else if (!header_value(headers, "x-goog-api-key").empty() || starts_with(path, "/v1beta/") ||
               path.find(":generatecontent") != std::string::npos || path.find(":streamgeneratecontent") != std::string::npos) {
        r.provider = Provider::Gemini;
        r.base = trim_slash(up.gemini);
    } else {
        r.provider = Provider::OpenAI;  // /v1/responses, /v1/chat/completions, /v1/embeddings, ...
        r.base = trim_slash(up.openai);
    }
    return r;
}

std::string detect_agent(const Headers& headers) {
    const std::string ua = header_value(headers, "user-agent");
    const std::string l = lower(ua);
    if (l.find("claude-cli") != std::string::npos || l.find("claude-code") != std::string::npos) return "Claude Code";
    if (l.find("codex") != std::string::npos) return "Codex";
    if (l.find("geminicli") != std::string::npos || l.find("gemini-cli") != std::string::npos) return "Gemini CLI";
    if (l.find("cursor") != std::string::npos) return "Cursor";
    if (l.find("aider") != std::string::npos) return "Aider";
    if (l.find("anthropic/") != std::string::npos || l.find("anthropic-sdk") != std::string::npos) return "Anthropic SDK";
    if (l.find("openai/") != std::string::npos || l.find("openai-") != std::string::npos) return "OpenAI SDK";
    if (ua.empty()) return "unknown";
    const size_t cut = ua.find_first_of(" (");
    return ua.substr(0, std::min<size_t>(cut == std::string::npos ? ua.size() : cut, 40));
}

bool is_secret_header(std::string_view name) {
    const std::string n = lower(name);
    return n == "authorization" || n == "proxy-authorization" || n == "x-api-key" || n == "x-goog-api-key" ||
           n == "api-key" || n == "cookie" || n == "set-cookie" || n.find("token") != std::string::npos ||
           n.find("secret") != std::string::npos;
}

static std::string mask(const std::string& v) {
    // Keep the scheme and a short prefix so the user can tell keys apart, never enough to reuse them.
    std::string scheme, rest = v;
    const size_t sp = v.find(' ');
    if (sp != std::string::npos && sp < 10) {
        scheme = v.substr(0, sp + 1);
        rest = v.substr(sp + 1);
    }
    const size_t keep = std::min<size_t>(rest.size() / 4, 7);
    return scheme + rest.substr(0, keep) + "\xE2\x80\xA6(redacted)";
}

Headers redact_headers(const Headers& headers) {
    Headers out = headers;
    for (auto& [k, v] : out)
        if (is_secret_header(k)) v = mask(v);
    return out;
}

std::string redact_target(std::string_view target) {
    std::string t(target);
    const size_t q = t.find('?');
    if (q == std::string::npos) return t;
    size_t pos = q + 1;
    while (pos < t.size()) {
        size_t amp = t.find('&', pos);
        if (amp == std::string::npos) amp = t.size();
        const size_t eq = t.find('=', pos);
        if (eq != std::string::npos && eq < amp) {
            const std::string key = lower(std::string_view(t).substr(pos, eq - pos));
            if (key == "key" || key == "api_key" || key == "apikey" || key.find("token") != std::string::npos) {
                t.replace(eq + 1, amp - eq - 1, "(redacted)");
                amp = t.find('&', pos);
                if (amp == std::string::npos) amp = t.size();
            }
        }
        pos = amp + 1;
    }
    return t;
}

// ---------------------------------------------------------------------------------------------------------
// SSE
// ---------------------------------------------------------------------------------------------------------

std::vector<std::pair<std::string, std::string>> parse_sse(std::string_view body) {
    std::vector<std::pair<std::string, std::string>> events;
    std::string event, data;
    bool has_data = false;
    size_t pos = 0;
    auto flush = [&] {
        if (has_data || !event.empty()) events.emplace_back(event, data);
        event.clear();
        data.clear();
        has_data = false;
    };
    while (pos <= body.size()) {
        size_t nl = body.find('\n', pos);
        std::string_view line = body.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) {
            flush();
        } else if (line[0] != ':') {
            const size_t colon = line.find(':');
            std::string_view field = line.substr(0, colon);
            std::string_view value = colon == std::string_view::npos ? std::string_view{} : line.substr(colon + 1);
            if (!value.empty() && value[0] == ' ') value.remove_prefix(1);
            if (field == "event") event = std::string(value);
            else if (field == "data") {
                if (has_data) data += '\n';
                data += value;
                has_data = true;
            }
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    flush();
    return events;
}

// ---------------------------------------------------------------------------------------------------------
// requests
// ---------------------------------------------------------------------------------------------------------

static std::string text_of_content(const json& content, MessageInfo& m) {
    if (content.is_string()) return content.get<std::string>();
    std::string text;
    if (!content.is_array()) return text;
    for (const auto& b : content) {
        if (b.is_string()) { text += b.get<std::string>(); continue; }
        const std::string type = str(b, "type");
        if (type == "text" || type == "input_text" || type == "output_text") {
            if (!text.empty()) text += "\n";
            text += str(b, "text");
        } else if (type == "tool_use" || type == "function_call") {
            m.tool_uses++;
        } else if (type == "tool_result" || type == "function_call_output") {
            m.tool_results++;
            const json& c = b.contains("content") ? b["content"] : b.value("output", json());
            MessageInfo dummy;
            const std::string inner = text_of_content(c, dummy);
            if (!inner.empty()) {
                if (!text.empty()) text += "\n";
                text += "[tool result] " + inner;
            }
        } else if (type == "image" || type == "input_image" || type == "image_url") {
            m.images++;
        } else if (b.contains("text") && b["text"].is_string()) {  // Gemini parts
            if (!text.empty()) text += "\n";
            text += b["text"].get<std::string>();
        } else if (b.contains("functionCall")) {
            m.tool_uses++;
        } else if (b.contains("functionResponse")) {
            m.tool_results++;
        } else if (b.contains("inlineData")) {
            m.images++;
        }
    }
    return text;
}

static MessageInfo message_info(const std::string& role, const json& content, const json& whole) {
    MessageInfo m;
    m.role = role;
    m.text = text_of_content(content, m);
    const std::string dumped = whole.dump();
    m.chars = dumped.size();
    m.hash = fnv1a(dumped);
    return m;
}

RequestInfo parse_request(Provider provider, std::string_view target, std::string_view body) {
    RequestInfo r;
    const json j = json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return r;
    r.model = str(j, "model");
    r.stream = j.value("stream", false);
    r.max_tokens = num(j, "max_tokens") ? num(j, "max_tokens") : (num(j, "max_output_tokens") ? num(j, "max_output_tokens") : num(j, "max_completion_tokens"));

    auto add_tools = [&](const json& tools) {
        if (!tools.is_array()) return;
        r.tools_chars += tools.dump().size();
        for (const auto& t : tools) {
            std::string name = str(t, "name");
            if (name.empty() && t.contains("function")) name = str(t["function"], "name");
            if (name.empty() && t.contains("functionDeclarations") && t["functionDeclarations"].is_array()) {
                for (const auto& f : t["functionDeclarations"]) r.tool_names.push_back(str(f, "name"));
                continue;
            }
            if (name.empty()) name = str(t, "type");
            r.tool_names.push_back(name);
        }
    };

    if (provider == Provider::Anthropic) {
        if (j.contains("system")) {
            const json& s = j["system"];
            MessageInfo dummy;
            r.system = text_of_content(s, dummy);
            r.system_chars = s.dump().size();
        }
        if (j.contains("tools")) add_tools(j["tools"]);
        if (j.contains("messages") && j["messages"].is_array())
            for (const auto& m : j["messages"]) r.messages.push_back(message_info(str(m, "role"), m.value("content", json()), m));
    } else if (provider == Provider::Gemini) {
        const std::string t(target);
        const size_t mp = t.find("/models/");
        if (r.model.empty() && mp != std::string::npos) {
            const size_t start = mp + 8;
            const size_t end = t.find_first_of(":?", start);
            r.model = t.substr(start, end == std::string::npos ? std::string::npos : end - start);
        }
        r.stream = t.find(":streamGenerateContent") != std::string::npos;
        const json* si = j.contains("systemInstruction") ? &j["systemInstruction"] : (j.contains("system_instruction") ? &j["system_instruction"] : nullptr);
        if (si) {
            MessageInfo dummy;
            r.system = text_of_content(si->value("parts", json()), dummy);
            r.system_chars = si->dump().size();
        }
        if (j.contains("tools")) add_tools(j["tools"]);
        if (j.contains("contents") && j["contents"].is_array())
            for (const auto& m : j["contents"]) r.messages.push_back(message_info(str(m, "role"), m.value("parts", json()), m));
        if (j.contains("generationConfig")) r.max_tokens = num(j["generationConfig"], "maxOutputTokens");
    } else {  // OpenAI: chat completions or responses
        if (j.contains("tools")) add_tools(j["tools"]);
        if (j.contains("instructions") && j["instructions"].is_string()) {
            r.system = j["instructions"].get<std::string>();
            r.system_chars = r.system.size();
        }
        auto take_messages = [&](const json& arr) {
            for (const auto& m : arr) {
                std::string role = str(m, "role");
                const std::string type = str(m, "type");
                if (role.empty()) role = type.empty() ? "?" : type;  // function_call, function_call_output, reasoning
                json content = m.contains("content") ? m["content"] : json();
                if (type == "function_call") content = json::array({{{"type", "function_call"}}});
                if (type == "function_call_output") content = json::array({{{"type", "function_call_output"}, {"output", m.value("output", json())}}});
                MessageInfo info = message_info(role, content, m);
                if (m.contains("tool_calls") && m["tool_calls"].is_array()) info.tool_uses += static_cast<int>(m["tool_calls"].size());
                if (role == "system" || role == "developer") {
                    r.system += (r.system.empty() ? "" : "\n") + info.text;
                    r.system_chars += info.chars;
                    continue;
                }
                r.messages.push_back(std::move(info));
            }
        };
        if (j.contains("messages") && j["messages"].is_array()) take_messages(j["messages"]);
        if (j.contains("input")) {
            if (j["input"].is_string()) {
                MessageInfo m;
                m.role = "user";
                m.text = j["input"].get<std::string>();
                m.chars = m.text.size();
                m.hash = fnv1a(m.text);
                r.messages.push_back(m);
            } else if (j["input"].is_array()) {
                take_messages(j["input"]);
            }
        }
    }
    for (const auto& m : r.messages) r.messages_chars += m.chars;
    return r;
}

// ---------------------------------------------------------------------------------------------------------
// responses
// ---------------------------------------------------------------------------------------------------------

static void anthropic_usage(const json& u, Usage& usage) {
    if (!u.is_object()) return;
    if (has_num(u, "input_tokens")) usage.input = num(u, "input_tokens");
    if (has_num(u, "output_tokens")) usage.output = num(u, "output_tokens");
    if (has_num(u, "cache_read_input_tokens")) usage.cache_read = num(u, "cache_read_input_tokens");
    if (u.contains("cache_creation") && u["cache_creation"].is_object()) {
        usage.cache_write_5m = num(u["cache_creation"], "ephemeral_5m_input_tokens");
        usage.cache_write_1h = num(u["cache_creation"], "ephemeral_1h_input_tokens");
    } else if (has_num(u, "cache_creation_input_tokens")) {
        usage.cache_write_5m = num(u, "cache_creation_input_tokens");
        usage.cache_write_1h = 0;
    }
    if (u.contains("output_tokens_details") && u["output_tokens_details"].is_object())
        usage.reasoning = num(u["output_tokens_details"], "thinking_tokens");
}

static void parse_anthropic(std::string_view ct, std::string_view body, ResponseInfo& r) {
    auto take_message = [&](const json& msg) {
        r.model = str(msg, "model").empty() ? r.model : str(msg, "model");
        if (msg.contains("usage")) anthropic_usage(msg["usage"], r.usage);
        if (!str(msg, "stop_reason").empty()) r.stop_reason = str(msg, "stop_reason");
    };
    if (ct.find("event-stream") == std::string_view::npos) {
        const json j = json::parse(body, nullptr, false);
        if (j.is_discarded()) return;
        if (j.contains("error")) { r.error = str(j["error"], "message"); return; }
        take_message(j);
        if (j.contains("content") && j["content"].is_array())
            for (const auto& b : j["content"]) {
                const std::string type = str(b, "type");
                if (type == "text") r.text += str(b, "text");
                else if (type == "thinking") r.thinking += str(b, "thinking");
                else if (type == "tool_use" || type == "server_tool_use") r.tool_calls.push_back({str(b, "id"), str(b, "name"), b.value("input", json::object()).dump()});
            }
        return;
    }
    std::map<int, size_t> tool_index;  // content block index -> tool_calls index
    for (const auto& [ev, data] : parse_sse(body)) {
        const json j = json::parse(data, nullptr, false);
        if (j.is_discarded()) continue;
        const std::string type = str(j, "type").empty() ? ev : str(j, "type");
        if (type == "message_start" && j.contains("message")) {
            take_message(j["message"]);
        } else if (type == "content_block_start" && j.contains("content_block")) {
            const json& b = j["content_block"];
            const std::string bt = str(b, "type");
            if (bt == "tool_use" || bt == "server_tool_use") {
                tool_index[static_cast<int>(num(j, "index"))] = r.tool_calls.size();
                r.tool_calls.push_back({str(b, "id"), str(b, "name"), ""});
            } else if (bt == "text") {
                r.text += str(b, "text");
            }
        } else if (type == "content_block_delta" && j.contains("delta")) {
            const json& d = j["delta"];
            const std::string dt = str(d, "type");
            if (dt == "text_delta") r.text += str(d, "text");
            else if (dt == "thinking_delta") r.thinking += str(d, "thinking");
            else if (dt == "input_json_delta") {
                auto it = tool_index.find(static_cast<int>(num(j, "index")));
                if (it != tool_index.end()) r.tool_calls[it->second].input += str(d, "partial_json");
            }
        } else if (type == "message_delta") {
            if (j.contains("delta") && !str(j["delta"], "stop_reason").empty()) r.stop_reason = str(j["delta"], "stop_reason");
            if (j.contains("usage")) anthropic_usage(j["usage"], r.usage);
        } else if (type == "error" && j.contains("error")) {
            r.error = str(j["error"], "type") + ": " + str(j["error"], "message");
        }
    }
}

static void openai_usage(const json& u, Usage& usage) {
    if (!u.is_object()) return;
    // Responses API: input_tokens/output_tokens; Chat Completions: prompt_tokens/completion_tokens.
    // Both count cached tokens inside the input total, so subtract them.
    const bool responses = has_num(u, "input_tokens");
    const int64_t in = responses ? num(u, "input_tokens") : num(u, "prompt_tokens");
    const int64_t out = responses ? num(u, "output_tokens") : num(u, "completion_tokens");
    const json details = u.value(responses ? "input_tokens_details" : "prompt_tokens_details", json::object());
    const int64_t cached = num(details, "cached_tokens");
    const json odet = u.value(responses ? "output_tokens_details" : "completion_tokens_details", json::object());
    usage.input = std::max<int64_t>(0, in - cached);
    usage.cache_read = cached;
    usage.output = out;
    usage.reasoning = num(odet, "reasoning_tokens");
}

static void parse_openai(std::string_view ct, std::string_view body, ResponseInfo& r) {
    auto take_responses_object = [&](const json& resp) {
        if (!str(resp, "model").empty()) r.model = str(resp, "model");
        if (resp.contains("usage")) openai_usage(resp["usage"], r.usage);
        if (!str(resp, "status").empty()) r.stop_reason = str(resp, "status");
        if (resp.contains("error") && resp["error"].is_object()) r.error = str(resp["error"], "message");
    };
    auto take_output_items = [&](const json& output) {
        if (!output.is_array()) return;
        for (const auto& item : output) {
            const std::string type = str(item, "type");
            if (type == "message" && item.contains("content") && item["content"].is_array()) {
                for (const auto& c : item["content"]) r.text += str(c, "text");
            } else if (type == "function_call" || type == "custom_tool_call" || type == "local_shell_call") {
                r.tool_calls.push_back({str(item, "call_id"), str(item, "name").empty() ? type : str(item, "name"),
                                        item.contains("arguments") ? str(item, "arguments") : item.value("input", json()).dump()});
            }
        }
    };
    if (ct.find("event-stream") == std::string_view::npos) {
        const json j = json::parse(body, nullptr, false);
        if (j.is_discarded()) return;
        if (j.contains("error") && j["error"].is_object()) { r.error = str(j["error"], "message"); return; }
        if (j.contains("choices")) {  // chat completions
            r.model = str(j, "model");
            if (j.contains("usage")) openai_usage(j["usage"], r.usage);
            for (const auto& c : j["choices"]) {
                const json msg = c.value("message", json::object());
                r.text += str(msg, "content");
                if (!str(c, "finish_reason").empty()) r.stop_reason = str(c, "finish_reason");
                if (msg.contains("tool_calls") && msg["tool_calls"].is_array())
                    for (const auto& t : msg["tool_calls"])
                        r.tool_calls.push_back({str(t, "id"), str(t.value("function", json::object()), "name"), str(t.value("function", json::object()), "arguments")});
            }
        } else {  // responses
            take_responses_object(j);
            take_output_items(j.value("output", json()));
        }
        return;
    }
    std::map<int64_t, size_t> chat_tools;        // chat: tool_calls[].index -> our index
    std::map<std::string, size_t> resp_tools;    // responses: item_id -> our index
    bool saw_completed_output = false;
    for (const auto& [ev, data] : parse_sse(body)) {
        if (data == "[DONE]") continue;
        const json j = json::parse(data, nullptr, false);
        if (j.is_discarded()) continue;
        const std::string type = str(j, "type").empty() ? ev : str(j, "type");
        if (j.contains("choices")) {  // chat completions chunk
            if (!str(j, "model").empty()) r.model = str(j, "model");
            if (j.contains("usage") && j["usage"].is_object()) openai_usage(j["usage"], r.usage);
            for (const auto& c : j["choices"]) {
                const json d = c.value("delta", json::object());
                r.text += str(d, "content");
                if (!str(c, "finish_reason").empty()) r.stop_reason = str(c, "finish_reason");
                if (d.contains("tool_calls") && d["tool_calls"].is_array())
                    for (const auto& t : d["tool_calls"]) {
                        const int64_t idx = num(t, "index");
                        auto it = chat_tools.find(idx);
                        if (it == chat_tools.end()) {
                            it = chat_tools.emplace(idx, r.tool_calls.size()).first;
                            r.tool_calls.push_back({str(t, "id"), "", ""});
                        }
                        const json f = t.value("function", json::object());
                        if (!str(f, "name").empty()) r.tool_calls[it->second].name = str(f, "name");
                        r.tool_calls[it->second].input += str(f, "arguments");
                    }
            }
        } else if (type == "response.output_text.delta") {
            r.text += str(j, "delta");
        } else if (type == "response.reasoning_summary_text.delta" || type == "response.reasoning_text.delta") {
            r.thinking += str(j, "delta");
        } else if (type == "response.output_item.added" && j.contains("item")) {
            const json& item = j["item"];
            const std::string it = str(item, "type");
            if (it == "function_call" || it == "custom_tool_call" || it == "local_shell_call") {
                resp_tools[str(item, "id")] = r.tool_calls.size();
                r.tool_calls.push_back({str(item, "call_id"), str(item, "name").empty() ? it : str(item, "name"), ""});
            }
        } else if (type == "response.function_call_arguments.delta" || type == "response.custom_tool_call_input.delta") {
            auto it = resp_tools.find(str(j, "item_id"));
            if (it != resp_tools.end()) r.tool_calls[it->second].input += str(j, "delta");
        } else if ((type == "response.completed" || type == "response.incomplete" || type == "response.failed") && j.contains("response")) {
            take_responses_object(j["response"]);
            if (r.text.empty() && r.tool_calls.empty() && !saw_completed_output) {
                take_output_items(j["response"].value("output", json()));
                saw_completed_output = true;
            }
        } else if (type == "error") {
            r.error = str(j, "message").empty() ? data : str(j, "message");
        }
    }
}

static void gemini_chunk(const json& j, ResponseInfo& r) {
    if (!j.is_object()) return;
    if (j.contains("error")) { r.error = str(j["error"], "message"); return; }
    if (!str(j, "modelVersion").empty()) r.model = str(j, "modelVersion");
    if (j.contains("usageMetadata")) {
        const json& u = j["usageMetadata"];
        const int64_t prompt = num(u, "promptTokenCount");
        const int64_t cached = num(u, "cachedContentTokenCount");
        r.usage.input = std::max<int64_t>(0, prompt - cached);
        r.usage.cache_read = cached;
        r.usage.reasoning = num(u, "thoughtsTokenCount");
        r.usage.output = num(u, "candidatesTokenCount") + r.usage.reasoning;
    }
    if (j.contains("candidates") && j["candidates"].is_array())
        for (const auto& c : j["candidates"]) {
            if (!str(c, "finishReason").empty()) r.stop_reason = str(c, "finishReason");
            const json parts = c.value("content", json::object()).value("parts", json::array());
            for (const auto& p : parts) {
                if (p.contains("functionCall")) {
                    const json& f = p["functionCall"];
                    r.tool_calls.push_back({str(f, "id"), str(f, "name"), f.value("args", json::object()).dump()});
                } else if (p.value("thought", false)) {
                    r.thinking += str(p, "text");
                } else {
                    r.text += str(p, "text");
                }
            }
        }
}

static void parse_gemini(std::string_view ct, std::string_view body, ResponseInfo& r) {
    if (ct.find("event-stream") != std::string_view::npos) {
        for (const auto& [ev, data] : parse_sse(body)) {
            const json j = json::parse(data, nullptr, false);
            if (!j.is_discarded()) gemini_chunk(j, r);
        }
        return;
    }
    const json j = json::parse(body, nullptr, false);
    if (j.is_discarded()) return;
    if (j.is_array()) {  // streamGenerateContent without alt=sse returns a JSON array of chunks
        for (const auto& c : j) gemini_chunk(c, r);
    } else {
        gemini_chunk(j, r);
    }
}

ResponseInfo parse_response(Provider provider, std::string_view content_type, std::string_view body) {
    ResponseInfo r;
    const std::string ct = lower(content_type);
    switch (provider) {
        case Provider::Anthropic: parse_anthropic(ct, body, r); break;
        case Provider::Gemini: parse_gemini(ct, body, r); break;
        default: parse_openai(ct, body, r); break;
    }
    return r;
}

}  // namespace llmtap
