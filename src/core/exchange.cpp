// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// exchange.cpp - the thread-safe Store. The proxy threads mutate exchanges while the UI thread
// reads them: every access goes through one mutex, and the UI works on copies (summaries / get).

#include "exchange.h"

namespace llmtap {

const char* provider_name(Provider p) {
    switch (p) {
        case Provider::Anthropic: return "Anthropic";
        case Provider::OpenAI: return "OpenAI";
        case Provider::Gemini: return "Gemini";
        default: return "Other";
    }
}

uint64_t Store::add(Exchange e) {
    std::lock_guard<std::mutex> lock(mu_);
    e.id = next_id_++;
    e.version = 1;
    const uint64_t id = e.id;
    items_.push_back(std::make_shared<Exchange>(std::move(e)));
    return id;
}

void Store::mutate(uint64_t id, const std::function<void(Exchange&)>& fn) {
    std::function<void(const Exchange&)> cb;
    std::optional<Exchange> finished;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto it = items_.rbegin(); it != items_.rend(); ++it) {
            if ((*it)->id != id) continue;
            const bool was_done = (*it)->done;
            fn(**it);
            (*it)->version++;
            if (!was_done && (*it)->done && on_done_) {
                cb = on_done_;
                finished = **it;
            }
            break;
        }
    }
    if (cb && finished) cb(*finished);
}

std::optional<Exchange> Store::get(uint64_t id) const {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto it = items_.rbegin(); it != items_.rend(); ++it)
        if ((*it)->id == id) return **it;
    return std::nullopt;
}

uint64_t Store::version_of(uint64_t id) const {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto it = items_.rbegin(); it != items_.rend(); ++it)
        if ((*it)->id == id) return (*it)->version;
    return 0;
}

std::vector<ExchangeSummary> Store::summaries() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<ExchangeSummary> out;
    out.reserve(items_.size());
    for (const auto& p : items_) {
        const Exchange& e = *p;
        ExchangeSummary s;
        s.id = e.id;
        s.started = e.started;
        s.agent = e.agent;
        s.model = !e.response.model.empty() ? e.response.model : e.request.model;
        s.target = e.target;
        s.provider = e.provider;
        s.status = e.status;
        s.done = e.done;
        s.usage = e.response.usage;
        s.cost_usd = e.cost_usd;
        s.ttfb_ms = e.ttfb_ms;
        s.total_ms = e.total_ms;
        s.tool_calls = e.response.tool_calls.size();
        s.error = !e.transport_error.empty() ? e.transport_error : e.response.error;
        s.version = e.version;
        out.push_back(std::move(s));
    }
    return out;
}

size_t Store::size() const {
    std::lock_guard<std::mutex> lock(mu_);
    return items_.size();
}

void Store::clear() {
    std::lock_guard<std::mutex> lock(mu_);
    items_.clear();
}

std::vector<Exchange> Store::all() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<Exchange> out;
    out.reserve(items_.size());
    for (const auto& p : items_) out.push_back(*p);
    return out;
}

void Store::set_on_done(std::function<void(const Exchange&)> cb) {
    std::lock_guard<std::mutex> lock(mu_);
    on_done_ = std::move(cb);
}

}  // namespace llmtap
