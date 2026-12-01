// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// ui.h - the llmtap window (Dear ImGui): live list of calls on the left, details on the right.
#pragma once

#include "exchange.h"
#include "pricing.h"
#include "proxy.h"

#include <imgui.h>

#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace llmtap {

struct UiFonts {
    ImFont* ui = nullptr;
    ImFont* mono = nullptr;
};

class App {
public:
    App(Store& store, PriceTable& prices, ProxyConfig config, std::string prices_path);
    ~App();

    void start_proxy();
    void frame(UiFonts fonts);       // draws the whole UI for one frame
    void open_file(const std::string& path);
    void load_demo_data();           // synthetic calls, for screenshots and trying the UI
    bool wants_redraw();             // true when something changed since the last call
    void set_initial_tab(std::string tab) { initial_tab_ = std::move(tab); }

private:
    void draw_toolbar();
    void draw_list(float width);
    void draw_details();
    void draw_overview(const Exchange& e);
    void draw_conversation(const Exchange& e);
    void draw_response(const Exchange& e);
    void draw_tools(const Exchange& e);
    void draw_raw(const Exchange& e);
    void draw_setup_popup();
    void draw_save_popup();
    void draw_open_popup();
    void draw_prices_popup();
    void refresh_selected();

    Store& store_;
    PriceTable& prices_;
    ProxyConfig config_;
    std::string prices_path_;
    std::unique_ptr<Proxy> proxy_;
    std::string proxy_error_;
    int port_edit_ = 8788;

    std::vector<ExchangeSummary> rows_;
    uint64_t selected_id_ = 0;
    uint64_t selected_version_ = 0;
    std::optional<Exchange> selected_;
    std::string raw_request_, raw_response_, raw_req_headers_, raw_resp_headers_;
    size_t prefix_unchanged_ = 0;  // messages identical to the previous call of the same agent
    uint64_t previous_id_ = 0;

    char filter_[128] = "";
    bool follow_ = true;
    bool show_setup_ = false, show_save_ = false, show_open_ = false, show_prices_ = false;
    std::string save_path_, open_path_, status_message_;
    UiFonts fonts_;
    uint64_t last_seen_change_ = 0;
    std::string initial_tab_;
    std::set<uint64_t> expanded_;  // conversation messages unfolded by the user
};

}  // namespace llmtap
