// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// proxy.h - a local reverse proxy: agents talk to http://127.0.0.1:PORT, llmtap forwards to the real API over
// HTTPS, streams the answer back unchanged and records everything (with credentials masked) in a Store.
#pragma once

#include "exchange.h"
#include "pricing.h"
#include "protocols.h"

#include <atomic>
#include <memory>
#include <string>
#include <thread>

namespace httplib { class Server; }

namespace llmtap {

struct ProxyConfig {
    std::string host = "127.0.0.1";  // never listen on other interfaces by default: requests carry API keys
    int port = 8788;                 // 0 = pick a free port
    Upstreams upstreams;
    long connect_timeout_s = 20;
};

class Proxy {
public:
    Proxy(Store& store, const PriceTable& prices, ProxyConfig config);
    ~Proxy();
    Proxy(const Proxy&) = delete;
    Proxy& operator=(const Proxy&) = delete;

    bool start(std::string& error);  // binds and serves on a background thread
    void stop();                     // aborts in-flight upstream transfers
    bool running() const { return running_.load(); }
    int port() const { return port_; }
    std::string base_url() const;
    const ProxyConfig& config() const { return config_; }

private:
    void serve();

    Store& store_;
    const PriceTable& prices_;
    ProxyConfig config_;
    std::unique_ptr<httplib::Server> server_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::shared_ptr<std::atomic<bool>> shutting_down_;
    int port_ = 0;
};

// Shell lines to point each agent at the proxy.
std::string setup_instructions(const std::string& base_url);

}  // namespace llmtap
