// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// Core tests: protocol parsers on realistic samples, routing, redaction, pricing, and the proxy end to end
// against a local fake upstream (streaming, errors, unreachable upstream, client abort).
#include "protocols.h"
#include "proxy.h"
#include "session_file.h"

#include <httplib.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

using namespace llmtap;

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) { ++g_pass; } else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { auto _a = (a); auto _b = (b); if (_a == _b) { ++g_pass; } else { ++g_fail; std::printf("FAIL %s:%d  %s == %s\n", __FILE__, __LINE__, #a, #b); } } while (0)
#define SECTION(name) std::printf("== %s\n", name)

// ---------------------------------------------------------------------------------------------------------
static const char* kAnthropicStream =
    "event: message_start\n"
    "data: {\"type\":\"message_start\",\"message\":{\"id\":\"msg_1\",\"model\":\"claude-opus-5-5\",\"usage\":{\"input_tokens\":12,"
    "\"cache_creation_input_tokens\":300,\"cache_read_input_tokens\":4000,\"cache_creation\":{\"ephemeral_5m_input_tokens\":100,"
    "\"ephemeral_1h_input_tokens\":200},\"output_tokens\":1}}}\n\n"
    "event: content_block_start\n"
    "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
    "event: content_block_delta\n"
    "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"Let me read \"}}\n\n"
    "event: content_block_delta\n"
    "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"the file.\"}}\n\n"
    "event: content_block_start\n"
    "data: {\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"tool_use\",\"id\":\"toolu_1\",\"name\":\"Read\",\"input\":{}}}\n\n"
    "event: content_block_delta\n"
    "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"file_path\\\":\"}}\n\n"
    "event: content_block_delta\n"
    "data: {\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"\\\"main.cpp\\\"}\"}}\n\n"
    "event: message_delta\n"
    "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},\"usage\":{\"output_tokens\":57}}\n\n"
    "event: message_stop\n"
    "data: {\"type\":\"message_stop\"}\n\n";

static const char* kResponsesStream =
    "event: response.created\n"
    "data: {\"type\":\"response.created\",\"response\":{\"model\":\"gpt-5.1-codex\"}}\n\n"
    "event: response.output_item.added\n"
    "data: {\"type\":\"response.output_item.added\",\"item\":{\"id\":\"fc_1\",\"type\":\"function_call\",\"name\":\"shell\",\"call_id\":\"call_9\"}}\n\n"
    "event: response.function_call_arguments.delta\n"
    "data: {\"type\":\"response.function_call_arguments.delta\",\"item_id\":\"fc_1\",\"delta\":\"{\\\"cmd\\\":[\\\"ls\\\"]}\"}\n\n"
    "event: response.output_text.delta\n"
    "data: {\"type\":\"response.output_text.delta\",\"delta\":\"Listing files\"}\n\n"
    "event: response.completed\n"
    "data: {\"type\":\"response.completed\",\"response\":{\"model\":\"gpt-5.1-codex\",\"status\":\"completed\",\"usage\":{\"input_tokens\":5000,"
    "\"input_tokens_details\":{\"cached_tokens\":4096},\"output_tokens\":250,\"output_tokens_details\":{\"reasoning_tokens\":200}}}}\n\n";

static const char* kChatStream =
    "data: {\"model\":\"gpt-4.1\",\"choices\":[{\"delta\":{\"content\":\"Hel\"}}]}\n\n"
    "data: {\"model\":\"gpt-4.1\",\"choices\":[{\"delta\":{\"content\":\"lo\",\"tool_calls\":[{\"index\":0,\"id\":\"c1\",\"function\":{\"name\":\"get_weather\",\"arguments\":\"{\\\"city\\\":\"}}]}}]}\n\n"
    "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"\\\"Paris\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\n"
    "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":100,\"completion_tokens\":20,\"prompt_tokens_details\":{\"cached_tokens\":64}}}\n\n"
    "data: [DONE]\n\n";

static const char* kGeminiSse =
    "data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"Bonjour\"}],\"role\":\"model\"}}],\"modelVersion\":\"gemini-3-pro\"}\r\n\r\n"
    "data: {\"candidates\":[{\"content\":{\"parts\":[{\"functionCall\":{\"name\":\"read_file\",\"args\":{\"path\":\"a.txt\"}}}]},\"finishReason\":\"STOP\"}],"
    "\"usageMetadata\":{\"promptTokenCount\":900,\"cachedContentTokenCount\":500,\"candidatesTokenCount\":30,\"thoughtsTokenCount\":10}}\r\n\r\n";

static const char* kAnthropicRequest = R"({
  "model": "claude-opus-5-5", "max_tokens": 32000, "stream": true,
  "system": [{"type": "text", "text": "You are Claude Code."}, {"type": "text", "text": "Be concise."}],
  "tools": [{"name": "Read", "input_schema": {"type": "object"}}, {"name": "Bash", "input_schema": {"type": "object"}}],
  "messages": [
    {"role": "user", "content": "Fix the bug in main.cpp"},
    {"role": "assistant", "content": [{"type": "text", "text": "Reading it."}, {"type": "tool_use", "id": "t1", "name": "Read", "input": {}}]},
    {"role": "user", "content": [{"type": "tool_result", "tool_use_id": "t1", "content": "int main() {}"}]}
  ]})";

// ---------------------------------------------------------------------------------------------------------
static void test_parsers() {
    SECTION("Anthropic stream");
    ResponseInfo a = parse_response(Provider::Anthropic, "text/event-stream; charset=utf-8", kAnthropicStream);
    CHECK_EQ(a.model, std::string("claude-opus-5-5"));
    CHECK_EQ(a.text, std::string("Let me read the file."));
    CHECK_EQ(a.tool_calls.size(), size_t(1));
    if (!a.tool_calls.empty()) {
        CHECK_EQ(a.tool_calls[0].name, std::string("Read"));
        CHECK_EQ(a.tool_calls[0].input, std::string("{\"file_path\":\"main.cpp\"}"));
    }
    CHECK_EQ(a.stop_reason, std::string("tool_use"));
    CHECK_EQ(a.usage.input, int64_t(12));
    CHECK_EQ(a.usage.output, int64_t(57));  // message_delta overrides message_start's 1
    CHECK_EQ(a.usage.cache_read, int64_t(4000));
    CHECK_EQ(a.usage.cache_write_5m, int64_t(100));
    CHECK_EQ(a.usage.cache_write_1h, int64_t(200));

    SECTION("Anthropic JSON + error");
    ResponseInfo aj = parse_response(Provider::Anthropic, "application/json",
        R"({"model":"claude-haiku-5-5","content":[{"type":"text","text":"Hi"}],"stop_reason":"end_turn","usage":{"input_tokens":5,"output_tokens":2}})");
    CHECK_EQ(aj.text, std::string("Hi"));
    CHECK_EQ(aj.usage.output, int64_t(2));
    ResponseInfo ae = parse_response(Provider::Anthropic, "application/json", R"({"type":"error","error":{"type":"overloaded_error","message":"Overloaded"}})");
    CHECK_EQ(ae.error, std::string("Overloaded"));

    SECTION("OpenAI Responses stream (Codex)");
    ResponseInfo r = parse_response(Provider::OpenAI, "text/event-stream", kResponsesStream);
    CHECK_EQ(r.model, std::string("gpt-5.1-codex"));
    CHECK_EQ(r.text, std::string("Listing files"));
    CHECK_EQ(r.tool_calls.size(), size_t(1));
    if (!r.tool_calls.empty()) CHECK_EQ(r.tool_calls[0].input, std::string("{\"cmd\":[\"ls\"]}"));
    CHECK_EQ(r.usage.input, int64_t(904));  // 5000 - 4096 cached
    CHECK_EQ(r.usage.cache_read, int64_t(4096));
    CHECK_EQ(r.usage.reasoning, int64_t(200));

    SECTION("OpenAI Chat Completions stream");
    ResponseInfo c = parse_response(Provider::OpenAI, "text/event-stream", kChatStream);
    CHECK_EQ(c.text, std::string("Hello"));
    CHECK_EQ(c.tool_calls.size(), size_t(1));
    if (!c.tool_calls.empty()) {
        CHECK_EQ(c.tool_calls[0].name, std::string("get_weather"));
        CHECK_EQ(c.tool_calls[0].input, std::string("{\"city\":\"Paris\"}"));
    }
    CHECK_EQ(c.usage.input, int64_t(36));
    CHECK_EQ(c.usage.cache_read, int64_t(64));
    CHECK_EQ(c.stop_reason, std::string("tool_calls"));

    SECTION("Gemini SSE (CRLF) and JSON array");
    ResponseInfo g = parse_response(Provider::Gemini, "text/event-stream", kGeminiSse);
    CHECK_EQ(g.text, std::string("Bonjour"));
    CHECK_EQ(g.tool_calls.size(), size_t(1));
    CHECK_EQ(g.usage.input, int64_t(400));
    CHECK_EQ(g.usage.cache_read, int64_t(500));
    CHECK_EQ(g.usage.output, int64_t(40));
    ResponseInfo ga = parse_response(Provider::Gemini, "application/json",
        R"([{"candidates":[{"content":{"parts":[{"text":"a"}]}}]},{"candidates":[{"content":{"parts":[{"text":"b"}]}}],"usageMetadata":{"promptTokenCount":3,"candidatesTokenCount":2}}])");
    CHECK_EQ(ga.text, std::string("ab"));
    CHECK_EQ(ga.usage.output, int64_t(2));

    SECTION("Request parsing");
    RequestInfo q = parse_request(Provider::Anthropic, "/v1/messages", kAnthropicRequest);
    CHECK_EQ(q.model, std::string("claude-opus-5-5"));
    CHECK(q.stream);
    CHECK_EQ(q.max_tokens, int64_t(32000));
    CHECK_EQ(q.system, std::string("You are Claude Code.\nBe concise."));
    CHECK_EQ(q.tool_names.size(), size_t(2));
    CHECK_EQ(q.messages.size(), size_t(3));
    if (q.messages.size() == 3) {
        CHECK_EQ(q.messages[1].tool_uses, 1);
        CHECK_EQ(q.messages[2].tool_results, 1);
        CHECK(q.messages[2].text.find("int main") != std::string::npos);
    }
    CHECK(q.tools_chars > 0 && q.system_chars > 0 && q.messages_chars > 0);
    RequestInfo o = parse_request(Provider::OpenAI, "/v1/responses",
        R"({"model":"gpt-5.1-codex","instructions":"You are Codex.","input":[{"type":"message","role":"user","content":[{"type":"input_text","text":"ls"}]},{"type":"function_call","name":"shell","arguments":"{}","call_id":"c"},{"type":"function_call_output","call_id":"c","output":"a.txt"}],"tools":[{"type":"function","name":"shell"}],"stream":true})");
    CHECK_EQ(o.system, std::string("You are Codex."));
    CHECK_EQ(o.messages.size(), size_t(3));
    CHECK_EQ(o.tool_names.size(), size_t(1));
    RequestInfo gq = parse_request(Provider::Gemini, "/v1beta/models/gemini-3-pro:streamGenerateContent?alt=sse",
        R"({"systemInstruction":{"parts":[{"text":"Be brief"}]},"contents":[{"role":"user","parts":[{"text":"hi"}]}],"tools":[{"functionDeclarations":[{"name":"a"},{"name":"b"}]}]})");
    CHECK_EQ(gq.model, std::string("gemini-3-pro"));
    CHECK(gq.stream);
    CHECK_EQ(gq.system, std::string("Be brief"));
    CHECK_EQ(gq.tool_names.size(), size_t(2));
}

static void test_routing_redaction_pricing() {
    SECTION("Routing");
    Upstreams up;
    CHECK(resolve_route("/v1/messages?beta=true", {}, up).provider == Provider::Anthropic);
    CHECK(resolve_route("/v1/models", {{"anthropic-version", "2023-06-01"}}, up).provider == Provider::Anthropic);
    // Claude Code's connectivity check (seen live: HEAD /api/hello, no Anthropic header)
    CHECK(resolve_route("/api/hello", {{"User-Agent", "Bun/1.4.4"}}, up).provider == Provider::Anthropic);
    CHECK(resolve_route("/v1/models", {{"User-Agent", "claude-cli/2.1.325 (external, cli)"}}, up).provider == Provider::Anthropic);
    CHECK(resolve_route("/v1/models", {{"anthropic-beta", "oauth-2025-04-20"}}, up).provider == Provider::Anthropic);
    CHECK(resolve_route("/v1/responses", {}, up).provider == Provider::OpenAI);
    CHECK(resolve_route("/v1/chat/completions", {}, up).provider == Provider::OpenAI);
    CHECK(resolve_route("/v1beta/models/x:streamGenerateContent", {}, up).provider == Provider::Gemini);
    Route pr = resolve_route("/openai/v1/responses", {{"anthropic-version", "x"}}, up);
    CHECK(pr.provider == Provider::OpenAI);  // explicit prefix wins over headers
    CHECK_EQ(pr.target, std::string("/v1/responses"));
    CHECK_EQ(pr.base, std::string("https://api.openai.com"));

    SECTION("Agent detection");
    CHECK_EQ(detect_agent({{"User-Agent", "claude-cli/2.1.325 (external, cli)"}}), std::string("Claude Code"));
    CHECK_EQ(detect_agent({{"user-agent", "codex_cli_rs/0.80.0"}}), std::string("Codex"));
    CHECK_EQ(detect_agent({{"User-Agent", "GeminiCLI/1.2.0 (win32; x64)"}}), std::string("Gemini CLI"));

    SECTION("Redaction");
    Headers h = redact_headers({{"x-api-key", "sk-ant-api03-SECRETSECRETSECRET"}, {"Authorization", "Bearer sk-proj-TOPSECRETVALUE123"}, {"content-type", "application/json"}});
    CHECK(h[0].second.find("SECRETSECRET") == std::string::npos);
    CHECK(h[0].second.find("redacted") != std::string::npos);
    CHECK(h[1].second.rfind("Bearer ", 0) == 0);
    CHECK(h[1].second.find("TOPSECRET") == std::string::npos);
    CHECK_EQ(h[2].second, std::string("application/json"));
    CHECK_EQ(redact_target("/v1beta/models/m:generateContent?key=AIzaSECRET&alt=sse"), std::string("/v1beta/models/m:generateContent?key=(redacted)&alt=sse"));

    SECTION("Pricing");
    PriceTable p;
    Usage u;
    u.input = 1000000; u.output = 1000000; u.cache_read = 1000000; u.cache_write_5m = 1000000; u.cache_write_1h = 0;
    CHECK(std::fabs(p.cost("claude-opus-5-5", u) - (4.0 + 20.0 + 0.20 + 5.0)) < 1e-9);
    CHECK(p.find("anthropic.claude-sonnet-5-5") != nullptr);
    CHECK(p.find("claude-sonnet-5-5")->input == 2.0);
    CHECK_EQ(p.find("claude-sonnet-5")->model_prefix, std::string("claude-sonnet-5"));  // not confused with 5-5
    CHECK(p.cost("gpt-unknown", u) < 0);
}

// ---------------------------------------------------------------------------------------------------------
// End to end: fake upstream <-> proxy <-> client
// ---------------------------------------------------------------------------------------------------------
static void test_proxy_end_to_end() {
    SECTION("Proxy end to end");
    httplib::Server fake;
    std::atomic<int> requests{0};
    std::atomic<bool> saw_identity{false}, saw_key{false};
    fake.Post("/v1/messages", [&](const httplib::Request& req, httplib::Response& res) {
        ++requests;
        saw_identity = req.get_header_value("Accept-Encoding") == "identity";
        saw_key = req.get_header_value("x-api-key") == "sk-ant-test-SECRET-1234567890";
        if (req.get_header_value("x-test") == "429") {
            res.status = 429;
            res.set_header("retry-after", "7");
            res.set_content(R"({"type":"error","error":{"type":"rate_limit_error","message":"slow down"}})", "application/json");
            return;
        }
        // Stream the SSE body in pieces, 80 ms apart, like a model generating.
        auto parts = std::make_shared<std::vector<std::string>>();
        const std::string body = kAnthropicStream;
        for (size_t i = 0; i < body.size(); i += body.size() / 5 + 1) parts->push_back(body.substr(i, body.size() / 5 + 1));
        res.set_chunked_content_provider("text/event-stream", [parts](size_t, httplib::DataSink& sink) {
            for (const auto& p : *parts) {
                if (!sink.write(p.data(), p.size())) return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(80));
            }
            sink.done();
            return true;
        });
    });
    const int fake_port = fake.bind_to_any_port("127.0.0.1");
    std::thread fake_thread([&] { fake.listen_after_bind(); });
    fake.wait_until_ready();

    Store store;
    PriceTable prices;
    ProxyConfig cfg;
    cfg.port = 0;
    cfg.upstreams.anthropic = "http://127.0.0.1:" + std::to_string(fake_port);
    cfg.upstreams.openai = "http://127.0.0.1:1";  // nothing listens there
    Proxy proxy(store, prices, cfg);
    std::string err;
    CHECK(proxy.start(err));

    httplib::Client client("127.0.0.1", proxy.port());
    client.set_read_timeout(30, 0);
    httplib::Headers hdrs = {{"x-api-key", "sk-ant-test-SECRET-1234567890"}, {"anthropic-version", "2023-06-01"},
                             {"User-Agent", "claude-cli/9.9.9"}, {"Accept-Encoding", "gzip, br"}};
    std::string received;
    std::vector<double> chunk_times;
    const auto t0 = std::chrono::steady_clock::now();
    auto res = client.Post("/v1/messages", hdrs, kAnthropicRequest, "application/json",
                           [&](const char* data, size_t len) {
                               received.append(data, len);
                               chunk_times.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
                               return true;
                           });
    CHECK(res && res->status == 200);
    CHECK_EQ(received, std::string(kAnthropicStream));  // byte-for-byte passthrough
    CHECK(saw_identity.load());                         // we ask upstream for an uncompressed stream
    CHECK(saw_key.load());                              // the real key still reaches the API
    // Streaming, not buffering: the first bytes arrive long before the last ones.
    CHECK(chunk_times.size() >= 3);
    if (chunk_times.size() >= 3) CHECK(chunk_times.back() - chunk_times.front() > 200);
    if (res) CHECK_EQ(res->get_header_value("Content-Type"), std::string("text/event-stream"));

    // The exchange was captured and parsed, with the key masked.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    auto sums = store.summaries();
    CHECK_EQ(sums.size(), size_t(1));
    if (!sums.empty()) {
        auto e = store.get(sums[0].id);
        CHECK(e && e->done);
        if (e) {
            CHECK_EQ(e->agent, std::string("Claude Code"));
            CHECK_EQ(e->status, 200);
            CHECK_EQ(e->response.usage.output, int64_t(57));
            CHECK_EQ(e->request.messages.size(), size_t(3));
            CHECK(e->cost_usd > 0);
            CHECK(e->ttfb_ms >= 0 && e->total_ms >= e->ttfb_ms);
            bool leaked = false;
            for (const auto& [k, v] : e->request_headers) leaked |= v.find("SECRET-1234567890") != std::string::npos;
            CHECK(!leaked);
            CHECK(exchange_to_jsonl(*e).find("SECRET-1234567890") == std::string::npos);
        }
    }

    SECTION("Upstream error is passed through");
    httplib::Headers h429 = hdrs;
    h429.emplace("x-test", "429");
    auto r429 = client.Post("/v1/messages", h429, "{}", "application/json");
    CHECK(r429 && r429->status == 429);
    if (r429) {
        CHECK_EQ(r429->get_header_value("retry-after"), std::string("7"));
        CHECK(r429->body.find("rate_limit_error") != std::string::npos);
    }

    SECTION("Unreachable upstream gives a 502 and a recorded error");
    auto r502 = client.Post("/v1/responses", httplib::Headers{{"Authorization", "Bearer sk-x"}}, "{}", "application/json");
    CHECK(r502 && r502->status == 502);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    sums = store.summaries();
    CHECK_EQ(sums.size(), size_t(3));
    if (sums.size() == 3) CHECK(!sums[2].error.empty());

    SECTION("Client abort cancels the upstream request");
    std::atomic<bool> stopped_early{false};
    size_t got = 0;
    auto rab = client.Post("/v1/messages", hdrs, kAnthropicRequest, "application/json", [&](const char*, size_t len) {
        got += len;
        stopped_early = true;
        return false;  // hang up after the first chunk
    });
    (void)rab;
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    sums = store.summaries();
    CHECK(stopped_early.load());
    if (sums.size() == 4) {
        auto e = store.get(sums[3].id);
        CHECK(e && e->done);
        if (e) CHECK(e->response_body.size() < std::string(kAnthropicStream).size());
    }

    SECTION("Session save and reload");
    const std::string path = (std::filesystem::temp_directory_path() / "llmtap_test_session.jsonl").string();
    CHECK(save_session(path, store.all(), err));
    Store reloaded;
    CHECK(load_session(path, reloaded, prices, err));
    CHECK(reloaded.size() >= 3);
    auto first = reloaded.get(reloaded.summaries()[0].id);
    CHECK(first && first->response.usage.output == 57);
    std::filesystem::remove(path);

    proxy.stop();
    fake.stop();
    fake_thread.join();
    CHECK(!proxy.running());
}

int main() {
    test_parsers();
    test_routing_redaction_pricing();
    test_proxy_end_to_end();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
