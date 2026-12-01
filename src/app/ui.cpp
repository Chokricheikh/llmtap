// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// ui.cpp - the Dear ImGui interface. Immediate mode: the whole UI is redrawn every frame from the
// Store's summaries, and the selected call is deep-copied only when its version changes. Sections:
// toolbar and totals, call list, detail tabs (overview, conversation, response, tools, raw),
// popups, and the synthetic demo session used for screenshots and first-time users.

#include "ui.h"

#include "protocols.h"
#include "session_file.h"

#include <imgui_stdlib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>

namespace llmtap {
namespace {

// Palette (works on the dark theme)
const ImVec4 kMuted(0.60f, 0.63f, 0.68f, 1.0f);
const ImVec4 kAccent(0.40f, 0.70f, 1.00f, 1.0f);
const ImVec4 kGood(0.35f, 0.80f, 0.45f, 1.0f);
const ImVec4 kWarn(0.95f, 0.75f, 0.30f, 1.0f);
const ImVec4 kBad(0.95f, 0.40f, 0.40f, 1.0f);
const ImU32 kSegSystem = IM_COL32(120, 140, 255, 255);
const ImU32 kSegTools = IM_COL32(200, 120, 255, 255);
const ImU32 kSegHistory = IM_COL32(90, 190, 170, 255);
const ImU32 kSegNew = IM_COL32(250, 190, 80, 255);

std::string time_str(std::chrono::system_clock::time_point tp) {
    const std::time_t t = std::chrono::system_clock::to_time_t(tp);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[16];
    std::strftime(buf, sizeof buf, "%H:%M:%S", &tm);
    return buf;
}

std::string money(double usd) {
    if (usd < 0) return "-";
    char buf[32];
    std::snprintf(buf, sizeof buf, usd < 0.01 ? "$%.4f" : "$%.3f", usd);
    return buf;
}

std::string ms_str(double ms) {
    if (ms < 0) return "-";
    char buf[32];
    if (ms < 1000) std::snprintf(buf, sizeof buf, "%.0f ms", ms);
    else std::snprintf(buf, sizeof buf, "%.1f s", ms / 1000.0);
    return buf;
}

std::string pretty_json(const std::string& s) {
    const auto j = nlohmann::json::parse(s, nullptr, false);
    if (j.is_discarded()) return s;
    return j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::string headers_text(const Headers& h) {
    std::string out;
    for (const auto& [k, v] : h) out += k + ": " + v + "\n";
    return out;
}

bool icontains(const std::string& hay, const char* needle) {
    if (!*needle) return true;
    std::string h = lower(hay), n = lower(needle);
    return h.find(n) != std::string::npos;
}

ImVec4 status_color(const ExchangeSummary& s) {
    if (!s.done) return kWarn;
    if (!s.error.empty() || s.status >= 400 || s.status == 0) return kBad;
    return kGood;
}

void help_marker(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    ImGui::SetItemTooltip("%s", text);
}

// A horizontal stacked bar with a legend: what fills the prompt.
void composition_bar(const std::vector<std::pair<std::string, std::pair<double, ImU32>>>& parts) {
    double total = 0;
    for (const auto& p : parts) total += p.second.first;
    if (total <= 0) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = ImGui::GetTextLineHeight() * 1.2f;
    float x = p0.x;
    for (const auto& p : parts) {
        const float seg = static_cast<float>(w * p.second.first / total);
        if (seg > 0.5f) dl->AddRectFilled(ImVec2(x, p0.y), ImVec2(x + seg, p0.y + h), p.second.second, 2.0f);
        x += seg;
    }
    ImGui::Dummy(ImVec2(w, h + 4));
    bool first = true;
    for (const auto& p : parts) {
        char label[128];
        std::snprintf(label, sizeof label, "%s ~%s tok (%.0f%%)", p.first.c_str(),
                      human_count(static_cast<int64_t>(p.second.first)).c_str(), 100.0 * p.second.first / total);
        const float s = ImGui::GetTextLineHeight() * 0.7f;
        const float item_w = s + 8 + ImGui::CalcTextSize(label).x;
        if (!first) {
            ImGui::SameLine(0, 18);
            if (ImGui::GetContentRegionAvail().x < item_w) ImGui::NewLine();  // wrap the legend
        }
        first = false;
        const ImVec2 c = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(ImVec2(c.x, c.y + s * 0.25f), ImVec2(c.x + s, c.y + s * 1.25f), p.second.second, 2.0f);
        ImGui::Dummy(ImVec2(s + 4, s));
        ImGui::SameLine();
        ImGui::TextUnformatted(label);
    }
}

// A plausible source file for the demo's Read result (line-numbered like Claude Code's Read tool).
std::string demo_file() {
    static const char* const body[] = {
        "#include \"server.h\"", "#include \"db/pool.h\"", "", "namespace api {", "",
        "void Server::register_routes(Router& router) {",
        "    router.get(\"/health\", [this](const Request&, Response& res) {",
        "        if (!db_.ping()) {           // throws when the pool was closed",
        "            res.status = 500;", "            return;", "        }",
        "        res.json({{\"status\", \"ok\"}, {\"version\", kVersion}});", "    });",
        "    router.get(\"/orders/:id\", [this](const Request& req, Response& res) {",
        "        res.json(orders_.find(req.param(\"id\")));", "    });", "}", ""};
    const int n = static_cast<int>(sizeof(body) / sizeof(body[0]));
    std::string f;
    for (int rep = 0; rep < 24; ++rep)
        for (int k = 0; k < n; ++k) {
            char buf[160];
            std::snprintf(buf, sizeof buf, "%5d  %s\n", rep * n + k + 1, body[k]);
            f += buf;
        }
    return f;
}

std::string default_save_path() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
    const char* home = std::getenv("USERPROFILE");
#else
    localtime_r(&t, &tm);
    const char* home = std::getenv("HOME");
#endif
    char name[64];
    std::strftime(name, sizeof name, "llmtap-%Y%m%d-%H%M%S.jsonl", &tm);
    std::filesystem::path dir = home ? std::filesystem::path(home) / "Documents" : std::filesystem::current_path();
    if (!std::filesystem::exists(dir)) dir = home ? std::filesystem::path(home) : std::filesystem::current_path();
    return (dir / name).string();
}

}  // namespace

App::App(Store& store, PriceTable& prices, ProxyConfig config, std::string prices_path)
    : store_(store), prices_(prices), config_(std::move(config)), prices_path_(std::move(prices_path)) {
    port_edit_ = config_.port;
}

App::~App() {
    if (proxy_) proxy_->stop();
}

void App::start_proxy() {
    if (proxy_) proxy_->stop();
    config_.port = port_edit_;
    proxy_ = std::make_unique<Proxy>(store_, prices_, config_);
    proxy_error_.clear();
    if (!proxy_->start(proxy_error_)) proxy_.reset();
}

bool App::wants_redraw() {
    uint64_t sig = store_.size();
    for (const auto& s : store_.summaries()) sig = sig * 1315423911u + s.version;
    if (sig == last_seen_change_) return false;
    last_seen_change_ = sig;
    return true;
}

void App::open_file(const std::string& path) {
    std::string err;
    const size_t before = store_.size();
    if (load_session(path, store_, prices_, err))
        status_message_ = "Opened " + std::to_string(store_.size() - before) + " calls from " + path;
    else
        status_message_ = "Error: " + err;
}

// ---------------------------------------------------------------------------------------------------------

void App::frame(UiFonts fonts) {
    fonts_ = fonts;
    rows_ = store_.summaries();

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("llmtap", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    draw_toolbar();
    ImGui::Separator();

    const float list_w = std::max(420.0f, ImGui::GetContentRegionAvail().x * 0.46f);
    ImGui::BeginChild("list", ImVec2(list_w, 0), ImGuiChildFlags_ResizeX);
    draw_list(list_w);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("details", ImVec2(0, 0));
    draw_details();
    ImGui::EndChild();

    draw_setup_popup();
    draw_save_popup();
    draw_open_popup();
    draw_prices_popup();
    ImGui::End();
}

void App::draw_toolbar() {
    if (proxy_ && proxy_->running()) {
        ImGui::TextColored(kGood, "\xE2\x97\x8F");
        ImGui::SameLine();
        ImGui::Text("Listening on %s", proxy_->base_url().c_str());
        ImGui::SameLine();
        if (ImGui::Button("Connect an agent")) show_setup_ = true;
    } else {
        ImGui::TextColored(kBad, "\xE2\x97\x8F");
        ImGui::SameLine();
        ImGui::TextUnformatted(proxy_error_.empty() ? "Proxy stopped" : proxy_error_.c_str());
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        ImGui::InputInt("##port", &port_edit_, 0);
        ImGui::SameLine();
        if (ImGui::Button("Start")) start_proxy();
    }
    ImGui::SameLine(0, 24);
    if (ImGui::Button("Open")) { open_path_.clear(); show_open_ = true; }
    ImGui::SameLine();
    if (ImGui::Button("Save")) { save_path_ = default_save_path(); show_save_ = true; }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) { store_.clear(); selected_id_ = 0; selected_.reset(); }
    ImGui::SameLine();
    if (ImGui::Button("Prices")) show_prices_ = true;

    // Totals
    int64_t in = 0, cached = 0, written = 0, out = 0;
    double cost = 0;
    bool cost_partial = false;
    std::map<std::string, std::pair<int, double>> by_agent;
    for (const auto& r : rows_) {
        in += std::max<int64_t>(0, r.usage.input);
        cached += r.usage.cache_read;
        written += r.usage.cache_write_5m + r.usage.cache_write_1h;
        out += std::max<int64_t>(0, r.usage.output);
        if (r.cost_usd >= 0) cost += r.cost_usd; else if (r.done && r.usage.known()) cost_partial = true;
        auto& a = by_agent[r.agent];
        a.first++;
        if (r.cost_usd > 0) a.second += r.cost_usd;
    }
    ImGui::Text("%zu call%s", rows_.size(), rows_.size() == 1 ? "" : "s");
    ImGui::SameLine(0, 18);
    ImGui::TextColored(kMuted, "input");
    ImGui::SameLine();
    ImGui::Text("%s", human_count(in).c_str());
    ImGui::SameLine(0, 12);
    ImGui::TextColored(kMuted, "cache read");
    ImGui::SameLine();
    ImGui::Text("%s", human_count(cached).c_str());
    ImGui::SameLine(0, 12);
    ImGui::TextColored(kMuted, "cache write");
    ImGui::SameLine();
    ImGui::Text("%s", human_count(written).c_str());
    ImGui::SameLine(0, 12);
    ImGui::TextColored(kMuted, "output");
    ImGui::SameLine();
    ImGui::Text("%s", human_count(out).c_str());
    ImGui::SameLine(0, 18);
    ImGui::TextColored(kAccent, "%s%s", money(cost).c_str(), cost_partial ? "+" : "");
    if (cost_partial) ImGui::SetItemTooltip("Some calls use models without a price. Add them with the Prices button.");
    for (const auto& [agent, v] : by_agent) {
        ImGui::SameLine(0, 18);
        ImGui::TextColored(kMuted, "%s:", agent.c_str());
        ImGui::SameLine();
        ImGui::Text("%d (%s)", v.first, money(v.second).c_str());
    }
    if (!status_message_.empty()) {
        ImGui::TextColored(status_message_.rfind("Error", 0) == 0 ? kBad : kMuted, "%s", status_message_.c_str());
    }
}

void App::draw_list(float) {
    ImGui::SetNextItemWidth(-200);
    ImGui::InputTextWithHint("##filter", "Filter: agent, model, path, error...", filter_, sizeof filter_);
    ImGui::SameLine();
    ImGui::Checkbox("Follow new calls", &follow_);

    const ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                                  ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Hideable;
    if (!ImGui::BeginTable("calls", 10, flags)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    // Fixed widths from sample text: auto-fit would squeeze columns when the first rows are short.
    auto w = [](const char* sample) { return ImGui::CalcTextSize(sample).x + 6; };
    ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, w("00:00:00"));
    ImGui::TableSetupColumn("Agent", ImGuiTableColumnFlags_WidthFixed, w("Claude Code"));
    ImGui::TableSetupColumn("Model", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, w("Status"));
    ImGui::TableSetupColumn("In", ImGuiTableColumnFlags_WidthFixed, w("999k"));
    ImGui::TableSetupColumn("Cached", ImGuiTableColumnFlags_WidthFixed, w("Cached"));
    ImGui::TableSetupColumn("Out", ImGuiTableColumnFlags_WidthFixed, w("99.9k"));
    ImGui::TableSetupColumn("Tools", ImGuiTableColumnFlags_WidthFixed, w("Tools"));
    ImGui::TableSetupColumn("Cost", ImGuiTableColumnFlags_WidthFixed, w("$0.0000"));
    ImGui::TableSetupColumn("Time taken", ImGuiTableColumnFlags_WidthFixed, w("Time taken"));
    ImGui::TableHeadersRow();

    static size_t last_count = 0;
    const bool grew = rows_.size() > last_count;
    last_count = rows_.size();

    for (const auto& r : rows_) {
        if (filter_[0] && !icontains(r.agent, filter_) && !icontains(r.model, filter_) && !icontains(r.target, filter_) &&
            !icontains(r.error, filter_))
            continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const bool sel = r.id == selected_id_;
        char label[48];
        std::snprintf(label, sizeof label, "%s##%llu", time_str(r.started).c_str(), static_cast<unsigned long long>(r.id));
        if (ImGui::Selectable(label, sel, ImGuiSelectableFlags_SpanAllColumns)) {
            selected_id_ = r.id;
            follow_ = false;
        }
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(r.agent.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(r.model.empty() ? r.target.c_str() : r.model.c_str());
        ImGui::TableNextColumn();
        if (!r.done) ImGui::TextColored(kWarn, "...");
        else if (r.status == 0) ImGui::TextColored(kBad, "ERR");
        else ImGui::TextColored(status_color(r), "%d", r.status);
        if (!r.error.empty()) ImGui::SetItemTooltip("%s", r.error.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(human_count(r.usage.input).c_str());
        ImGui::TableNextColumn();
        ImGui::TextColored(kMuted, "%s", r.usage.cache_read ? human_count(r.usage.cache_read).c_str() : "");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(human_count(r.usage.output).c_str());
        ImGui::TableNextColumn();
        if (r.tool_calls) ImGui::Text("%zu", r.tool_calls);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(money(r.cost_usd).c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(ms_str(r.total_ms).c_str());
    }
    if (follow_ && !rows_.empty()) {
        selected_id_ = rows_.back().id;
        if (grew) ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndTable();
}

void App::refresh_selected() {
    if (!selected_id_) { selected_.reset(); return; }
    const uint64_t v = store_.version_of(selected_id_);
    if (selected_ && selected_->id == selected_id_ && v == selected_version_) return;
    selected_ = store_.get(selected_id_);
    selected_version_ = v;
    if (!selected_) return;
    raw_request_ = pretty_json(selected_->request_body);
    raw_response_ = selected_->response_body;
    if (raw_response_.size() > 2'000'000) raw_response_ = raw_response_.substr(0, 2'000'000) + "\n... (truncated in view)";
    raw_req_headers_ = selected_->method + " " + selected_->upstream_url + "\n\n" + headers_text(selected_->request_headers);
    raw_resp_headers_ = "HTTP " + std::to_string(selected_->status) + "\n\n" + headers_text(selected_->response_headers);

    // Diff against the previous call of the same agent/provider: which messages are new?
    prefix_unchanged_ = 0;
    previous_id_ = 0;
    for (auto it = rows_.rbegin(); it != rows_.rend(); ++it) {
        if (it->id >= selected_id_ || it->agent != selected_->agent || it->provider != selected_->provider) continue;
        auto prev = store_.get(it->id);
        if (!prev || prev->request.messages.empty()) continue;
        const auto& a = prev->request.messages;
        const auto& b = selected_->request.messages;
        size_t n = 0;
        while (n < a.size() && n < b.size() && a[n].hash == b[n].hash) ++n;
        if (n == 0) continue;  // a different conversation (e.g. a side request); keep looking
        prefix_unchanged_ = n;
        previous_id_ = prev->id;
        break;
    }
}

void App::draw_details() {
    refresh_selected();
    if (!selected_) {
        ImGui::Spacing();
        if (rows_.empty()) {
            ImGui::TextWrapped("No calls yet. Point an agent at llmtap, then use it as usual: every request it sends to the "
                               "model shows up here, live.");
            if (ImGui::Button("Show me how")) show_setup_ = true;
            ImGui::SameLine();
            if (ImGui::Button("Load demo data")) load_demo_data();
        } else {
            ImGui::TextDisabled("Select a call on the left.");
        }
        return;
    }
    const Exchange& e = *selected_;
    if (fonts_.ui) ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.25f);
    ImGui::Text("%s  \xC2\xB7  %s", e.agent.c_str(), (e.response.model.empty() ? e.request.model : e.response.model).c_str());
    if (fonts_.ui) ImGui::PopFont();
    ImGui::TextColored(kMuted, "%s %s  \xE2\x86\x92  %s", e.method.c_str(), e.target.c_str(), provider_name(e.provider));
    if (ImGui::BeginTabBar("tabs")) {
        auto flag = [&](const char* name) -> ImGuiTabItemFlags {
            if (initial_tab_ != name) return 0;
            return ImGuiTabItemFlags_SetSelected;
        };
        if (ImGui::BeginTabItem("Overview", nullptr, flag("overview"))) { draw_overview(e); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Conversation", nullptr, flag("conversation"))) { draw_conversation(e); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Response", nullptr, flag("response"))) { draw_response(e); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Tools", nullptr, flag("tools"))) { draw_tools(e); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Raw", nullptr, flag("raw"))) { draw_raw(e); ImGui::EndTabItem(); }
        initial_tab_.clear();
        ImGui::EndTabBar();
    }
}

void App::draw_overview(const Exchange& e) {
    ImGui::BeginChild("ov");
    const Usage& u = e.response.usage;
    if (!e.done) ImGui::TextColored(kWarn, "Streaming... %s received", human_count(static_cast<int64_t>(e.response_body.size())).c_str());
    if (!e.transport_error.empty()) ImGui::TextColored(kBad, "%s", e.transport_error.c_str());
    if (!e.response.error.empty()) ImGui::TextColored(kBad, "API error: %s", e.response.error.c_str());
    if (e.client_aborted) ImGui::TextColored(kWarn, "The agent closed the connection before the end (interrupted).");

    ImGui::SeparatorText("Timing");
    const double gen_s = (e.total_ms - e.ttfb_ms) / 1000.0;
    ImGui::Text("First byte %s   Total %s", ms_str(e.ttfb_ms).c_str(), ms_str(e.total_ms).c_str());
    if (u.output > 0 && gen_s > 0.05) {
        ImGui::SameLine(0, 18);
        ImGui::Text("~%.0f output tokens/s", u.output / gen_s);
    }
    ImGui::Text("Status %d   Stop reason: %s", e.status, e.response.stop_reason.empty() ? "-" : e.response.stop_reason.c_str());

    ImGui::SeparatorText("Tokens and cost");
    if (!u.known()) {
        ImGui::TextDisabled(e.done ? "This response did not report token usage." : "Waiting for the usage report...");
    } else if (ImGui::BeginTable("usage", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        const Price* p = prices_.find(e.response.model.empty() ? e.request.model : e.response.model);
        auto row = [&](const char* name, int64_t n, double per_m) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(name);
            ImGui::TableNextColumn(); ImGui::Text("%s", human_count(n).c_str());
            ImGui::TableNextColumn(); if (p && n > 0) ImGui::TextColored(kMuted, "%s", money(n * per_m / 1e6).c_str());
        };
        row("Input", std::max<int64_t>(0, u.input), p ? p->input : 0);
        row("Cache read", u.cache_read, p ? (p->cache_read >= 0 ? p->cache_read : p->input * 0.1) : 0);
        row("Cache write (5 min)", u.cache_write_5m, p ? (p->cache_write_5m >= 0 ? p->cache_write_5m : p->input * 1.25) : 0);
        row("Cache write (1 h)", u.cache_write_1h, p ? (p->cache_write_1h >= 0 ? p->cache_write_1h : p->input * 2.0) : 0);
        row("Output", std::max<int64_t>(0, u.output), p ? p->output : 0);
        if (u.reasoning > 0) row("  of which reasoning", u.reasoning, 0);
        ImGui::EndTable();
    }
    ImGui::Text("Estimated cost: %s", money(e.cost_usd).c_str());
    if (e.cost_usd < 0 && u.known()) help_marker("No price for this model. Add it in prices.json (Prices button).");
    if (u.total_input() > 0) {
        const double hit = 100.0 * u.cache_read / static_cast<double>(u.total_input());
        ImGui::Text("Prompt cache hit: %.0f%%", hit);
        help_marker("Share of the prompt served from the cache. High is good: cached tokens are much cheaper and faster.");
        if (hit < 30 && u.total_input() > 20000)
            ImGui::TextColored(kWarn, "Low cache hit on a large prompt: something early in the prompt changes between calls.");
    }

    ImGui::SeparatorText("What fills the prompt");
    const auto& r = e.request;
    double history = 0, fresh = 0;
    for (size_t i = 0; i < r.messages.size(); ++i) (i < prefix_unchanged_ ? history : fresh) += r.messages[i].chars / 4.0;
    if (prefix_unchanged_ == 0) { fresh = 0; history = 0; for (const auto& m : r.messages) history += m.chars / 4.0; }
    composition_bar({{"system prompt", {r.system_chars / 4.0, kSegSystem}},
                     {"tool definitions", {r.tools_chars / 4.0, kSegTools}},
                     {prefix_unchanged_ ? "previous messages" : "messages", {history, kSegHistory}},
                     {"new this call", {fresh, kSegNew}}});
    ImGui::TextColored(kMuted, "%zu messages, %zu tools. Sizes are estimates (about 4 characters per token).", r.messages.size(), r.tool_names.size());
    if (previous_id_)
        ImGui::TextColored(kMuted, "%zu message(s) added since the previous call of this agent; %zu unchanged.",
                           r.messages.size() - prefix_unchanged_, prefix_unchanged_);
    ImGui::EndChild();
}

void App::draw_conversation(const Exchange& e) {
    ImGui::BeginChild("conv");
    const auto& r = e.request;
    if (!r.system.empty() && ImGui::CollapsingHeader(("System prompt  (~" + human_count(static_cast<int64_t>(r.system_chars / 4)) + " tokens)").c_str())) {
        if (fonts_.mono) ImGui::PushFont(fonts_.mono, ImGui::GetStyle().FontSizeBase * 0.9f);
        ImGui::TextWrapped("%s", r.system.size() > 60000 ? (r.system.substr(0, 60000) + "\n...").c_str() : r.system.c_str());
        if (fonts_.mono) ImGui::PopFont();
    }
    for (size_t i = 0; i < r.messages.size(); ++i) {
        const auto& m = r.messages[i];
        const bool is_new = previous_id_ && i >= prefix_unchanged_;
        ImGui::PushID(static_cast<int>(i));
        const ImVec4 rc = m.role == "user" ? kAccent : (m.role == "assistant" || m.role == "model" ? kGood : kMuted);
        ImGui::TextColored(rc, "%s", m.role.c_str());
        ImGui::SameLine();
        ImGui::TextColored(kMuted, "~%s tok", human_count(static_cast<int64_t>(m.chars / 4)).c_str());
        if (m.tool_uses) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.8f, 0.5f, 1, 1), "%d tool call(s)", m.tool_uses); }
        if (m.tool_results) { ImGui::SameLine(); ImGui::TextColored(ImVec4(0.8f, 0.5f, 1, 1), "%d tool result(s)", m.tool_results); }
        if (m.images) { ImGui::SameLine(); ImGui::TextColored(kMuted, "%d image(s)", m.images); }
        if (is_new) { ImGui::SameLine(); ImGui::TextColored(kWarn, "NEW"); }
        if (!m.text.empty()) {
            // Long messages (file contents, command output) are folded to 12 lines / 1500 characters.
            const uint64_t key = (e.id << 20) ^ i;
            const bool expanded = expanded_.count(key) > 0;
            size_t cut = m.text.size(), lines = 0;
            for (size_t k = 0; k < m.text.size(); ++k)
                if (m.text[k] == '\n' && ++lines == 12) { cut = k; break; }
            cut = std::min<size_t>(cut, 1500);
            const bool long_text = cut < m.text.size();
            std::string text = (expanded || !long_text) ? m.text : m.text.substr(0, cut);
            if (expanded && text.size() > 200000) text = text.substr(0, 200000) + "\n... (see Raw for the rest)";
            ImGui::Indent();
            const bool mono = m.tool_results > 0 && fonts_.mono;
            if (mono) ImGui::PushFont(fonts_.mono, ImGui::GetStyle().FontSizeBase * 0.9f);
            ImGui::TextWrapped("%s", text.c_str());
            if (mono) ImGui::PopFont();
            if (long_text) {
                const std::string label = expanded ? "Show less" : "Show all (" + human_count(static_cast<int64_t>(m.text.size())) + " characters)";
                if (ImGui::SmallButton(label.c_str())) {
                    if (expanded) expanded_.erase(key);
                    else expanded_.insert(key);
                }
            }
            ImGui::Unindent();
        }
        ImGui::Separator();
        ImGui::PopID();
    }
    if (r.messages.empty()) ImGui::TextDisabled("No messages in this request.");
    ImGui::EndChild();
}

void App::draw_response(const Exchange& e) {
    ImGui::BeginChild("resp");
    const auto& r = e.response;
    if (!r.thinking.empty() && ImGui::CollapsingHeader("Reasoning (as returned by the API)")) ImGui::TextWrapped("%s", r.thinking.c_str());
    if (!r.text.empty()) {
        ImGui::SeparatorText("Text");
        ImGui::TextWrapped("%s", r.text.c_str());
    }
    if (!r.tool_calls.empty()) {
        ImGui::SeparatorText("Tool calls");
        for (size_t i = 0; i < r.tool_calls.size(); ++i) {
            const auto& t = r.tool_calls[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TextColored(ImVec4(0.8f, 0.5f, 1, 1), "%s", t.name.c_str());
            ImGui::SameLine();
            ImGui::TextColored(kMuted, "%s", t.id.c_str());
            if (fonts_.mono) ImGui::PushFont(fonts_.mono, ImGui::GetStyle().FontSizeBase * 0.9f);
            ImGui::Indent();
            ImGui::TextWrapped("%s", pretty_json(t.input).c_str());
            ImGui::Unindent();
            if (fonts_.mono) ImGui::PopFont();
            ImGui::PopID();
        }
    }
    if (r.text.empty() && r.tool_calls.empty() && r.thinking.empty())
        ImGui::TextDisabled(e.done ? "No text or tool calls could be read from this response (see Raw)." : "Streaming...");
    ImGui::EndChild();
}

void App::draw_tools(const Exchange& e) {
    ImGui::BeginChild("tools");
    const auto& r = e.request;
    ImGui::Text("%zu tools offered to the model, ~%s tokens of definitions on every call.", r.tool_names.size(),
                human_count(static_cast<int64_t>(r.tools_chars / 4)).c_str());
    help_marker("Tool definitions are sent with every request. Many large tools (MCP servers) make every call more expensive.");
    std::map<std::string, int> used;
    for (const auto& t : e.response.tool_calls) used[t.name]++;
    if (ImGui::BeginTable("toollist", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Tool");
        ImGui::TableSetupColumn("Called in this response");
        ImGui::TableHeadersRow();
        for (const auto& name : r.tool_names) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name.c_str());
            ImGui::TableNextColumn();
            if (used.count(name)) ImGui::TextColored(kGood, "%d", used[name]);
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

void App::draw_raw(const Exchange&) {
    if (fonts_.mono) ImGui::PushFont(fonts_.mono, ImGui::GetStyle().FontSizeBase * 0.9f);
    const float h = ImGui::GetContentRegionAvail().y;
    if (ImGui::BeginTabBar("raw")) {
        auto area = [&](const char* id, std::string& s) {
            ImGui::InputTextMultiline(id, &s, ImVec2(-FLT_MIN, h - ImGui::GetFrameHeightWithSpacing() * 2), ImGuiInputTextFlags_ReadOnly);
            if (ImGui::Button("Copy")) ImGui::SetClipboardText(s.c_str());
        };
        if (ImGui::BeginTabItem("Request body")) { area("##rq", raw_request_); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Response body")) { area("##rs", raw_response_); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Request headers")) { area("##rqh", raw_req_headers_); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Response headers")) { area("##rsh", raw_resp_headers_); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    if (fonts_.mono) ImGui::PopFont();
}

// ---------------------------------------------------------------------------------------------------------
// popups
// ---------------------------------------------------------------------------------------------------------

void App::draw_setup_popup() {
    if (show_setup_) { ImGui::OpenPopup("Connect an agent"); show_setup_ = false; }
    ImGui::SetNextWindowSize(ImVec2(640, 0), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Connect an agent", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        const std::string base = proxy_ ? proxy_->base_url() : "http://127.0.0.1:" + std::to_string(port_edit_);
        ImGui::TextWrapped("Start your agent from a terminal where its base URL points to llmtap. It keeps working exactly as "
                           "before: requests go through llmtap to the real API, with your own login or key.");
        ImGui::Spacing();
        std::string text = setup_instructions(base);
        if (fonts_.mono) ImGui::PushFont(fonts_.mono, ImGui::GetStyle().FontSizeBase * 0.9f);
        ImGui::InputTextMultiline("##setup", &text, ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 13), ImGuiInputTextFlags_ReadOnly);
        if (fonts_.mono) ImGui::PopFont();
        if (ImGui::Button("Copy")) ImGui::SetClipboardText(text.c_str());
        ImGui::SameLine();
        ImGui::TextColored(kMuted, "Keys are masked in llmtap and never written to disk.");
        ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - 60);
        if (ImGui::Button("Close", ImVec2(60, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void App::draw_save_popup() {
    if (show_save_) { ImGui::OpenPopup("Save session"); show_save_ = false; }
    ImGui::SetNextWindowSize(ImVec2(620, 0), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Save session", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextWrapped("Saves every completed call (prompts and responses included, credentials masked) as JSON Lines. "
                           "Reopen it later with Open, or drop the file on the window.");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##path", &save_path_);
        if (ImGui::Button("Save", ImVec2(90, 0))) {
            std::string err;
            if (save_session(save_path_, store_.all(), err)) status_message_ = "Saved to " + save_path_;
            else status_message_ = "Error: " + err;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void App::draw_open_popup() {
    if (show_open_) { ImGui::OpenPopup("Open session"); show_open_ = false; }
    ImGui::SetNextWindowSize(ImVec2(620, 0), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Open session", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextWrapped("Path of a .jsonl session saved by llmtap (or drop the file on the window):");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##openpath", &open_path_);
        if (ImGui::Button("Open", ImVec2(90, 0))) {
            open_file(open_path_);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void App::draw_prices_popup() {
    if (show_prices_) { ImGui::OpenPopup("Prices"); show_prices_ = false; }
    ImGui::SetNextWindowSize(ImVec2(680, 520), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Prices", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextWrapped("%s", PriceTable::source_note());
        ImGui::TextWrapped("Your overrides are read from: %s", prices_path_.c_str());
        ImGui::TextColored(kMuted, R"(Format: [{"model": "gpt-5.1", "input": 1.25, "output": 10, "cache_read": 0.125}])");
        if (ImGui::BeginTable("prices", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp, ImVec2(0, -ImGui::GetFrameHeightWithSpacing()))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Model");
            ImGui::TableSetupColumn("Input $/M");
            ImGui::TableSetupColumn("Output $/M");
            ImGui::TableSetupColumn("Cache read $/M");
            ImGui::TableSetupColumn("Cache write 5m $/M");
            ImGui::TableHeadersRow();
            for (const auto& p : prices_.prices()) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(p.model_prefix.c_str());
                ImGui::TableNextColumn(); ImGui::Text("%.2f", p.input);
                ImGui::TableNextColumn(); ImGui::Text("%.2f", p.output);
                ImGui::TableNextColumn(); ImGui::Text("%.3f", p.cache_read >= 0 ? p.cache_read : p.input * 0.1);
                ImGui::TableNextColumn(); ImGui::Text("%.3f", p.cache_write_5m >= 0 ? p.cache_write_5m : p.input * 1.25);
            }
            ImGui::EndTable();
        }
        if (ImGui::Button("Close", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        ImGui::TextColored(kMuted, "llmtap %s by %s - MIT License - %s", LLMTAP_VERSION, LLMTAP_AUTHOR, LLMTAP_HOMEPAGE);
        ImGui::EndPopup();
    }
}

// ---------------------------------------------------------------------------------------------------------
// demo data: a short, realistic Claude Code session (synthetic, no real data)
// ---------------------------------------------------------------------------------------------------------

void App::load_demo_data() {
    using nlohmann::json;
    const auto now = std::chrono::system_clock::now();
    // A Codex call and a failed one, to show other agents and errors.
    Exchange c;
    c.started = now - std::chrono::seconds(75);
    c.agent = "Codex";
    c.provider = Provider::OpenAI;
    c.method = "POST";
    c.target = "/v1/responses";
    c.status = 429;
    c.response_headers = {{"content-type", "application/json"}};
    c.request_body = R"({"model":"gpt-5.1-codex","instructions":"You are Codex.","input":"Add a unit test for pool.cpp","stream":true})";
    c.request = parse_request(c.provider, c.target, c.request_body);
    c.response_body = R"({"error":{"message":"Rate limit reached for requests","type":"requests"}})";
    c.response = parse_response(c.provider, "application/json", c.response_body);
    c.response.model = c.request.model;
    c.ttfb_ms = c.total_ms = 240;
    c.done = true;
    store_.add(std::move(c));
    json tools = json::array();
    for (const char* n : {"Bash", "Read", "Edit", "Write", "Glob", "Grep", "WebFetch", "TodoWrite", "mcp__github__create_pr"})
        tools.push_back({{"name", n}, {"description", std::string(n) + " tool. " + std::string(600, 'x')}, {"input_schema", {{"type", "object"}}}});
    const std::string system = "You are Claude Code, an interactive CLI tool that helps users with software engineering tasks. " + std::string(9000, '.');
    json messages = json::array();
    messages.push_back({{"role", "user"}, {"content", "The /health endpoint returns 500 since yesterday. Find out why and fix it."}});

    struct Step { const char* say; const char* tool; json input; std::string result; int64_t in, cr, cw, out; double ms; };
    const std::vector<Step> steps = {
        {"I'll look at the health handler first.", "Grep", {{"pattern", "health"}}, "src/api/server.cpp:212: router.get(\"/health\", ...)", 6, 0, 14800, 96, 2100},
        {"Found it. Reading the handler.", "Read", {{"file_path", "src/api/server.cpp"}}, demo_file(), 4, 14800, 4700, 120, 2600},
        {"The handler calls db.ping() on a closed pool. Checking recent changes.", "Bash", {{"command", "git log -5 --oneline -- src/db"}}, "a1b2c3 Close pool on idle timeout", 4, 19500, 160, 88, 1800},
        {"The idle timeout closes the pool and nothing reopens it. Fixing.", "Edit", {{"file_path", "src/db/pool.cpp"}, {"old_string", "close();"}, {"new_string", "if (!keep_alive_) close();"}}, "Applied 1 edit", 4, 19660, 420, 410, 4300},
        {"Running the tests.", "Bash", {{"command", "ctest --test-dir build --output-on-failure"}}, "100% tests passed, 0 tests failed out of 48", 4, 20080, 250, 64, 1500},
    };
    int64_t t_offset = -60;
    for (size_t i = 0; i <= steps.size(); ++i) {
        Exchange e;
        e.started = now + std::chrono::seconds(t_offset);
        t_offset += 9;
        e.agent = "Claude Code";
        e.provider = Provider::Anthropic;
        e.method = "POST";
        e.target = "/v1/messages?beta=true";
        e.upstream_url = "https://api.anthropic.com/v1/messages?beta=true";
        e.status = 200;
        e.request_headers = {{"anthropic-version", "2023-06-01"}, {"x-api-key", "sk-ant-\xE2\x80\xA6(redacted)"}, {"user-agent", "claude-cli/2.1.325"}};
        e.response_headers = {{"content-type", "text/event-stream; charset=utf-8"}};
        json req = {{"model", "claude-opus-5-5"}, {"max_tokens", 32000}, {"stream", true},
                    {"system", json::array({{{"type", "text"}, {"text", system}}})}, {"tools", tools}, {"messages", messages}};
        e.request_body = req.dump();
        e.request = parse_request(e.provider, e.target, e.request_body);
        if (i < steps.size()) {
            const Step& s = steps[i];
            json u = {{"input_tokens", s.in}, {"cache_read_input_tokens", s.cr}, {"cache_creation_input_tokens", s.cw}, {"output_tokens", s.out}};
            std::string sse = "event: message_start\ndata: " + json({{"type", "message_start"}, {"message", {{"model", "claude-opus-5-5"}, {"usage", u}}}}).dump() + "\n\n";
            sse += "event: content_block_delta\ndata: " + json({{"type", "content_block_delta"}, {"index", 0}, {"delta", {{"type", "text_delta"}, {"text", s.say}}}}).dump() + "\n\n";
            sse += "event: content_block_start\ndata: " + json({{"type", "content_block_start"}, {"index", 1}, {"content_block", {{"type", "tool_use"}, {"id", "toolu_" + std::to_string(i)}, {"name", s.tool}}}}).dump() + "\n\n";
            sse += "event: content_block_delta\ndata: " + json({{"type", "content_block_delta"}, {"index", 1}, {"delta", {{"type", "input_json_delta"}, {"partial_json", s.input.dump()}}}}).dump() + "\n\n";
            sse += "event: message_delta\ndata: " + json({{"type", "message_delta"}, {"delta", {{"stop_reason", "tool_use"}}}, {"usage", {{"output_tokens", s.out}}}}).dump() + "\n\n";
            e.response_body = sse;
            e.ttfb_ms = 620 + 90.0 * i;
            e.total_ms = s.ms;
            messages.push_back({{"role", "assistant"}, {"content", json::array({{{"type", "text"}, {"text", s.say}}, {{"type", "tool_use"}, {"id", "toolu_" + std::to_string(i)}, {"name", s.tool}, {"input", s.input}}})}});
            messages.push_back({{"role", "user"}, {"content", json::array({{{"type", "tool_result"}, {"tool_use_id", "toolu_" + std::to_string(i)}, {"content", s.result}}})}});
        } else {
            json u = {{"input_tokens", 4}, {"cache_read_input_tokens", 20330}, {"cache_creation_input_tokens", 180}, {"output_tokens", 142}};
            std::string sse = "event: message_start\ndata: " + json({{"type", "message_start"}, {"message", {{"model", "claude-opus-5-5"}, {"usage", u}}}}).dump() + "\n\n";
            sse += "event: content_block_delta\ndata: " + json({{"type", "content_block_delta"}, {"index", 0}, {"delta", {{"type", "text_delta"}, {"text", "Fixed: the idle timeout closed the DB pool and nothing reopened it, so /health failed on db.ping(). The pool now stays open when keep_alive is set; all 48 tests pass."}}}}).dump() + "\n\n";
            sse += "event: message_delta\ndata: " + json({{"type", "message_delta"}, {"delta", {{"stop_reason", "end_turn"}}}, {"usage", {{"output_tokens", 142}}}}).dump() + "\n\n";
            e.response_body = sse;
            e.ttfb_ms = 700;
            e.total_ms = 3900;
        }
        e.response = parse_response(e.provider, "text/event-stream", e.response_body);
        e.cost_usd = prices_.cost(e.response.model, e.response.usage);
        e.done = true;
        store_.add(std::move(e));
    }
}

}  // namespace llmtap
