// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// llmtap-cli: the proxy without a window. Prints one line per call, optionally records a session file.
//   llmtap-cli [--port 8788] [--log session.jsonl] [--prices prices.json] [--anthropic URL] [--openai URL] [--gemini URL]
//   llmtap-cli --summary session.jsonl      print a saved session
#include "proxy.h"
#include "session_file.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>

namespace {
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }
}  // namespace

int main(int argc, char** argv) {
    llmtap::ProxyConfig cfg;
    std::string log_path, prices_path, summary_path;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--port") cfg.port = std::atoi(next().c_str());
        else if (a == "--host") cfg.host = next();
        else if (a == "--log") log_path = next();
        else if (a == "--prices") prices_path = next();
        else if (a == "--anthropic") cfg.upstreams.anthropic = next();
        else if (a == "--openai") cfg.upstreams.openai = next();
        else if (a == "--gemini") cfg.upstreams.gemini = next();
        else if (a == "--summary") summary_path = next();
        else if (a == "--version") {
            std::printf("llmtap-cli %s\nCopyright (c) 2026 %s - MIT License\n%s\n", LLMTAP_VERSION, LLMTAP_AUTHOR, LLMTAP_HOMEPAGE);
            return 0;
        }
        else {
            std::printf("usage: %s [--version] [--port N] [--log file.jsonl] [--prices prices.json] [--anthropic URL] [--openai URL] [--gemini URL]\n"
                        "       %s --summary file.jsonl\n", argv[0], argv[0]);
            return a == "--help" || a == "-h" ? 0 : 2;
        }
    }

    llmtap::PriceTable prices;
    std::string error;
    if (!prices_path.empty() && !prices.load_file(prices_path, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }

    if (!summary_path.empty()) {
        llmtap::Store store;
        if (!llmtap::load_session(summary_path, store, prices, error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }
        double total = 0;
        int64_t in = 0, out = 0, cached = 0;
        for (const auto& e : store.all()) {
            std::printf("%s\n", llmtap::one_line_summary(e).c_str());
            if (e.cost_usd > 0) total += e.cost_usd;
            in += std::max<int64_t>(0, e.response.usage.input);
            out += std::max<int64_t>(0, e.response.usage.output);
            cached += e.response.usage.cache_read;
        }
        std::printf("-- %zu calls, input %s, cached %s, output %s, $%.4f\n", store.size(), llmtap::human_count(in).c_str(),
                    llmtap::human_count(cached).c_str(), llmtap::human_count(out).c_str(), total);
        return 0;
    }

    if (cfg.host != "127.0.0.1" && cfg.host != "localhost" && cfg.host != "::1")
        std::fprintf(stderr, "warning: listening on %s exposes the proxy (and the API keys passing through it) to your network\n", cfg.host.c_str());

    llmtap::Store store;
    std::mutex out_mu;
    std::ofstream log;
    if (!log_path.empty()) {
        log.open(log_path, std::ios::binary | std::ios::app);
        if (!log) { std::fprintf(stderr, "cannot write %s\n", log_path.c_str()); return 1; }
    }
    store.set_on_done([&](const llmtap::Exchange& e) {
        std::lock_guard<std::mutex> lock(out_mu);
        std::printf("%s\n", llmtap::one_line_summary(e).c_str());
        std::fflush(stdout);
        if (log) { log << llmtap::exchange_to_jsonl(e) << '\n'; log.flush(); }
    });

    llmtap::Proxy proxy(store, prices, cfg);
    if (!proxy.start(error)) {
        std::fprintf(stderr, "llmtap: %s\n", error.c_str());
        return 1;
    }
    std::printf("llmtap listening on %s\n\n%s\n", proxy.base_url().c_str(), llmtap::setup_instructions(proxy.base_url()).c_str());
    std::fflush(stdout);
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    while (!g_stop && proxy.running()) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    proxy.stop();
    return 0;
}
