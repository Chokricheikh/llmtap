// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// session_file.cpp - JSON Lines persistence. Only raw bodies and masked headers are stored; parsed
// fields are rebuilt on load, so old files benefit from parser improvements.

#include "session_file.h"

#include "protocols.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <ctime>
#include <fstream>

using nlohmann::json;

namespace llmtap {

static json headers_json(const Headers& h) {
    json a = json::array();
    for (const auto& [k, v] : h) a.push_back({k, is_secret_header(k) ? std::string("(redacted)") : v});
    return a;
}

static Headers headers_from(const json& a) {
    Headers h;
    if (a.is_array())
        for (const auto& p : a)
            if (p.is_array() && p.size() == 2) h.emplace_back(p[0].get<std::string>(), p[1].get<std::string>());
    return h;
}

std::string exchange_to_jsonl(const Exchange& e) {
    json j;
    j["llmtap"] = 1;
    j["started_ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(e.started.time_since_epoch()).count();
    j["agent"] = e.agent;
    j["provider"] = provider_name(e.provider);
    j["method"] = e.method;
    j["target"] = e.target;
    j["upstream_url"] = e.upstream_url;
    j["status"] = e.status;
    j["ttfb_ms"] = e.ttfb_ms;
    j["total_ms"] = e.total_ms;
    j["client_aborted"] = e.client_aborted;
    j["transport_error"] = e.transport_error;
    j["request_headers"] = headers_json(e.request_headers);
    j["response_headers"] = headers_json(e.response_headers);
    j["request_body"] = e.request_body;
    j["response_body"] = e.response_body;
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool save_session(const std::string& path, const std::vector<Exchange>& items, std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) { error = "cannot write " + path; return false; }
    for (const auto& e : items)
        if (e.done) out << exchange_to_jsonl(e) << '\n';
    return static_cast<bool>(out);
}

static Provider provider_from(const std::string& s) {
    if (s == "Anthropic") return Provider::Anthropic;
    if (s == "OpenAI") return Provider::OpenAI;
    if (s == "Gemini") return Provider::Gemini;
    return Provider::Other;
}

bool load_session(const std::string& path, Store& store, const PriceTable& prices, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { error = "cannot open " + path; return false; }
    std::string line;
    size_t n = 0, bad = 0;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const json j = json::parse(line, nullptr, false);
        if (j.is_discarded() || !j.contains("llmtap")) { ++bad; continue; }
        Exchange e;
        e.started = std::chrono::system_clock::time_point(std::chrono::milliseconds(j.value("started_ms", int64_t{0})));
        e.agent = j.value("agent", "");
        e.provider = provider_from(j.value("provider", ""));
        e.method = j.value("method", "");
        e.target = j.value("target", "");
        e.upstream_url = j.value("upstream_url", "");
        e.status = j.value("status", 0);
        e.ttfb_ms = j.value("ttfb_ms", -1.0);
        e.total_ms = j.value("total_ms", -1.0);
        e.client_aborted = j.value("client_aborted", false);
        e.transport_error = j.value("transport_error", "");
        e.request_headers = headers_from(j.value("request_headers", json::array()));
        e.response_headers = headers_from(j.value("response_headers", json::array()));
        e.request_body = j.value("request_body", "");
        e.response_body = j.value("response_body", "");
        e.request = parse_request(e.provider, e.target, e.request_body);
        e.response = parse_response(e.provider, header_value(e.response_headers, "content-type"), e.response_body);
        if (e.response.model.empty()) e.response.model = e.request.model;
        e.cost_usd = prices.cost(e.response.model, e.response.usage);
        e.done = true;
        store.add(std::move(e));
        ++n;
    }
    if (n == 0) { error = path + ": no llmtap exchanges found" + (bad ? " (" + std::to_string(bad) + " invalid lines)" : ""); return false; }
    return true;
}

std::string human_count(int64_t n) {
    char buf[32];
    if (n < 0) return "-";
    if (n >= 1000000) std::snprintf(buf, sizeof buf, "%.1fM", n / 1e6);
    else if (n >= 10000) std::snprintf(buf, sizeof buf, "%.0fk", n / 1e3);
    else if (n >= 1000) std::snprintf(buf, sizeof buf, "%.1fk", n / 1e3);
    else std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(n));
    return buf;
}

std::string one_line_summary(const Exchange& e) {
    const std::time_t t = std::chrono::system_clock::to_time_t(e.started);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char ts[16];
    std::strftime(ts, sizeof ts, "%H:%M:%S", &tm);
    const Usage& u = e.response.usage;
    std::string s = std::string(ts) + "  " + e.agent + "  " + (e.response.model.empty() ? e.request.model : e.response.model) +
                    "  " + std::to_string(e.status);
    if (u.known()) {
        s += "  in " + human_count(u.input > 0 ? u.input : 0);
        if (u.cache_read + u.cache_write_5m + u.cache_write_1h > 0)
            s += " (+" + human_count(u.cache_read) + " cached, " + human_count(u.cache_write_5m + u.cache_write_1h) + " written)";
        s += "  out " + human_count(u.output);
    }
    if (!e.response.tool_calls.empty()) s += "  tools " + std::to_string(e.response.tool_calls.size());
    char tail[64];
    if (e.cost_usd >= 0) { std::snprintf(tail, sizeof tail, "  $%.4f", e.cost_usd); s += tail; }
    if (e.total_ms >= 0) { std::snprintf(tail, sizeof tail, "  %.1fs", e.total_ms / 1000.0); s += tail; }
    if (!e.transport_error.empty()) s += "  ERROR " + e.transport_error;
    else if (!e.response.error.empty()) s += "  ERROR " + e.response.error;
    if (e.client_aborted) s += "  (client aborted)";
    return s;
}

}  // namespace llmtap
