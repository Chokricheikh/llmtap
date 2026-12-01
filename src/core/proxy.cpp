// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// proxy.cpp - how one request flows (threads in brackets):
//   1. [httplib worker] the agent's request arrives; it is parsed and stored, then forwarded.
//   2. [upstream thread] libcurl sends it to the real API. Header and body callbacks push the
//      status, headers and each body chunk into a Pipe (mutex + condition variable), and append
//      the chunk to the stored exchange.
//   3. [httplib worker] waits for the upstream headers, copies them to the response, then a
//      chunked content provider forwards each chunk to the agent as soon as it arrives.
//   4. If the agent disconnects, the Pipe's cancel flag makes curl's progress callback abort the
//      upstream transfer. When the transfer ends, the response is parsed and priced.

#include "proxy.h"

#include <curl/curl.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include <condition_variable>
#include <deque>
#include <mutex>

namespace llmtap {
namespace {

std::once_flag g_curl_once;

bool is_hop_by_hop(const std::string& name) {
    const std::string n = lower(name);
    return n == "connection" || n == "keep-alive" || n == "proxy-connection" || n == "transfer-encoding" ||
           n == "upgrade" || n == "te" || n == "trailer" || n == "host" || n == "content-length" ||
           n == "accept-encoding" || n == "content-encoding";
}

// Shared between the upstream (curl) thread and the downstream (httplib) content provider.
struct Pipe {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::string> chunks;
    bool headers_ready = false;
    bool finished = false;
    std::atomic<bool> cancel{false};
    int status = 0;
    Headers headers;
    std::string error;
};

struct Transfer {
    std::shared_ptr<Pipe> pipe;
    Store* store = nullptr;
    uint64_t id = 0;
    std::chrono::steady_clock::time_point t0;
    bool first_byte = false;
    std::shared_ptr<std::atomic<bool>> shutting_down;
};

size_t on_header(char* buf, size_t size, size_t n, void* user) {
    auto* t = static_cast<Transfer*>(user);
    const size_t len = size * n;
    std::string line(buf, len);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    std::lock_guard<std::mutex> lock(t->pipe->mu);
    if (line.rfind("HTTP/", 0) == 0) {  // status line (a new one resets, e.g. after "100 Continue")
        t->pipe->headers.clear();
        const size_t sp = line.find(' ');
        t->pipe->status = sp == std::string::npos ? 0 : std::atoi(line.c_str() + sp + 1);
    } else if (line.empty()) {
        if (t->pipe->status >= 200) {
            t->pipe->headers_ready = true;
            t->pipe->cv.notify_all();
        }
    } else {
        const size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string v = line.substr(colon + 1);
            while (!v.empty() && v.front() == ' ') v.erase(0, 1);
            t->pipe->headers.emplace_back(line.substr(0, colon), v);
        }
    }
    return len;
}

size_t on_body(char* buf, size_t size, size_t n, void* user) {
    auto* t = static_cast<Transfer*>(user);
    const size_t len = size * n;
    if (t->pipe->cancel.load()) return 0;
    std::string chunk(buf, len);
    if (!t->first_byte) {
        t->first_byte = true;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t->t0).count();
        t->store->mutate(t->id, [ms](Exchange& e) { e.ttfb_ms = ms; });
    }
    t->store->mutate(t->id, [&chunk](Exchange& e) { e.response_body += chunk; });
    {
        std::lock_guard<std::mutex> lock(t->pipe->mu);
        t->pipe->chunks.push_back(std::move(chunk));
    }
    t->pipe->cv.notify_all();
    return len;
}

int on_progress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* t = static_cast<Transfer*>(user);
    return (t->pipe->cancel.load() || t->shutting_down->load()) ? 1 : 0;  // non-zero aborts the transfer
}

void run_upstream(Transfer t, std::string url, std::string method, Headers headers, std::string body,
                  long connect_timeout, Provider provider, const PriceTable* prices) {
    CURL* curl = curl_easy_init();
    struct curl_slist* list = nullptr;
    for (const auto& [k, v] : headers) {
        if (is_hop_by_hop(k)) continue;
        list = curl_slist_append(list, (k + ": " + v).c_str());
    }
    list = curl_slist_append(list, "Accept-Encoding: identity");  // keep the stream readable for parsing
    list = curl_slist_append(list, "Expect:");                    // no 100-continue round trip

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, connect_timeout);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &t);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &t);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &t);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    if (method == "GET") {
        curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    } else if (method == "HEAD") {
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    } else {
        if (method != "POST") curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    }

    const CURLcode rc = curl_easy_perform(curl);
    curl_slist_free_all(list);
    curl_easy_cleanup(curl);

    std::string error;
    if (rc != CURLE_OK && !t.pipe->cancel.load()) error = std::string("upstream: ") + curl_easy_strerror(rc);
    const double total = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t.t0).count();
    int status;
    Headers resp_headers;
    {
        std::lock_guard<std::mutex> lock(t.pipe->mu);
        t.pipe->error = error;
        t.pipe->finished = true;
        status = t.pipe->status;
        resp_headers = t.pipe->headers;
    }
    t.pipe->cv.notify_all();

    const bool aborted = t.pipe->cancel.load();
    t.store->mutate(t.id, [&](Exchange& e) {
        e.status = status;
        e.response_headers = redact_headers(resp_headers);
        e.total_ms = total;
        e.transport_error = error;
        e.client_aborted = aborted;
        e.response = parse_response(provider, header_value(resp_headers, "content-type"), e.response_body);
        if (e.response.model.empty()) e.response.model = e.request.model;
        e.cost_usd = prices->cost(e.response.model, e.response.usage);
        e.done = true;
    });
}

}  // namespace

Proxy::Proxy(Store& store, const PriceTable& prices, ProxyConfig config)
    : store_(store), prices_(prices), config_(std::move(config)), shutting_down_(std::make_shared<std::atomic<bool>>(false)) {
    std::call_once(g_curl_once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

Proxy::~Proxy() { stop(); }

std::string Proxy::base_url() const { return "http://" + config_.host + ":" + std::to_string(port_); }

bool Proxy::start(std::string& error) {
    if (running_) return true;
    server_ = std::make_unique<httplib::Server>();
    server_->set_payload_max_length(256ull * 1024 * 1024);
    server_->set_read_timeout(600, 0);
    server_->set_write_timeout(600, 0);
    server_->set_keep_alive_timeout(120);
    server_->set_tcp_nodelay(true);

    auto handler = [this](const httplib::Request& req, httplib::Response& res) {
        if (req.path == "/__llmtap/health") {
            res.set_content("{\"ok\":true}", "application/json");
            return;
        }
        Headers in_headers;
        for (const auto& [k, v] : req.headers) {
            const std::string lk = lower(k);
            if (lk == "remote_addr" || lk == "remote_port" || lk == "local_addr" || lk == "local_port") continue;
            in_headers.emplace_back(k, v);
        }
        const std::string target = req.target.empty() ? req.path : req.target;
        const Route route = resolve_route(target, in_headers, config_.upstreams);

        Exchange e;
        e.started = std::chrono::system_clock::now();
        e.agent = detect_agent(in_headers);
        e.provider = route.provider;
        e.method = req.method;
        e.target = redact_target(route.target);
        e.upstream_url = route.base + redact_target(route.target);
        e.request_headers = redact_headers(in_headers);
        e.request_body = req.body;
        e.request = parse_request(route.provider, route.target, req.body);
        const uint64_t id = store_.add(std::move(e));

        auto pipe = std::make_shared<Pipe>();
        Transfer t;
        t.pipe = pipe;
        t.store = &store_;
        t.id = id;
        t.t0 = std::chrono::steady_clock::now();
        t.shutting_down = shutting_down_;
        std::thread(run_upstream, t, route.base + route.target, req.method, in_headers, req.body,
                    config_.connect_timeout_s, route.provider, &prices_).detach();

        std::unique_lock<std::mutex> lock(pipe->mu);
        pipe->cv.wait(lock, [&] { return pipe->headers_ready || pipe->finished; });
        if (!pipe->headers_ready) {  // failed before any response: answer like a gateway would
            res.status = 502;
            const std::string msg = pipe->error.empty() ? "upstream closed the connection" : pipe->error;
            res.set_content("{\"type\":\"error\",\"error\":{\"type\":\"llmtap_upstream_error\",\"message\":" +
                                nlohmann::json(msg).dump() + "}}",
                            "application/json");
            return;
        }
        res.status = pipe->status;
        std::string content_type = "application/octet-stream";
        for (const auto& [k, v] : pipe->headers) {
            if (is_hop_by_hop(k)) continue;
            if (lower(k) == "content-type") { content_type = v; continue; }
            res.set_header(k, v);
        }
        if (req.method == "HEAD") {
            // A HEAD answer has no body, so httplib never runs a content provider and reports it as
            // unfinished. Wait for the upstream to end instead, so the exchange is not marked aborted.
            pipe->cv.wait(lock, [&] { return pipe->finished; });
            res.set_header("Content-Type", content_type);
            return;
        }
        lock.unlock();

        res.set_chunked_content_provider(
            content_type,
            [pipe](size_t, httplib::DataSink& sink) {
                std::unique_lock<std::mutex> lk(pipe->mu);
                pipe->cv.wait(lk, [&] { return !pipe->chunks.empty() || pipe->finished; });
                while (!pipe->chunks.empty()) {
                    std::string c = std::move(pipe->chunks.front());
                    pipe->chunks.pop_front();
                    lk.unlock();
                    if (!sink.write(c.data(), c.size())) {  // the agent went away: stop the upstream request too
                        pipe->cancel.store(true);
                        return false;
                    }
                    lk.lock();
                }
                if (pipe->finished) sink.done();
                return true;
            },
            [pipe](bool success) {
                if (!success) pipe->cancel.store(true);
            });
    };

    const char* pattern = R"(/.*)";
    server_->Get(pattern, handler);
    server_->Post(pattern, handler);
    server_->Put(pattern, handler);
    server_->Patch(pattern, handler);
    server_->Delete(pattern, handler);
    server_->Options(pattern, handler);

    if (config_.port == 0) {
        port_ = server_->bind_to_any_port(config_.host);
        if (port_ <= 0) { error = "could not bind any port on " + config_.host; return false; }
    } else {
        if (!server_->bind_to_port(config_.host, config_.port)) {
            error = "port " + std::to_string(config_.port) + " on " + config_.host + " is already in use";
            return false;
        }
        port_ = config_.port;
    }
    shutting_down_->store(false);
    running_ = true;
    thread_ = std::thread([this] { serve(); });
    server_->wait_until_ready();
    return true;
}

void Proxy::serve() {
    server_->listen_after_bind();
    running_ = false;
}

void Proxy::stop() {
    if (!server_) return;
    shutting_down_->store(true);
    server_->stop();
    if (thread_.joinable()) thread_.join();
    running_ = false;
    server_.reset();
}

std::string setup_instructions(const std::string& base) {
    return "# Claude Code (any login: API key or subscription)\n"
           "export ANTHROPIC_BASE_URL=" + base + "\n\n"
           "# Codex / OpenAI SDKs\n"
           "export OPENAI_BASE_URL=" + base + "/v1\n\n"
           "# Gemini CLI\n"
           "export GOOGLE_GEMINI_BASE_URL=" + base + "\n\n"
           "# Windows PowerShell: $env:ANTHROPIC_BASE_URL=\"" + base + "\"\n"
           "# Any other client: use " + base + "/anthropic, /openai or /gemini as its base URL.\n";
}

}  // namespace llmtap
