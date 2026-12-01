// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// pricing.cpp - built-in price table and cost computation. Only prices from an official source are
// built in; everything else comes from the user's prices.json, so llmtap never invents a cost.

#include "pricing.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <sstream>

namespace llmtap {

const char* PriceTable::source_note() {
    return "Built-in prices: Anthropic first-party list prices (USD per million tokens) as of 2026-11. "
           "Cache writes are estimated at 1.25x input (5 min) and 2x input (1 h); cache reads at 10% of input unless "
           "listed. Verify at https://www.anthropic.com/pricing. Other providers: add them to prices.json.";
}

PriceTable::PriceTable() {
    // model prefix, input, output, cache read (-1 = 10% of input)
    prices_ = {
        {"claude-fable-5-2", 8.00, 40.00, 0.20},
        {"claude-mythos-5-2", 8.00, 40.00, 0.20},
        {"claude-fable-5-1", 10.00, 50.00},
        {"claude-mythos-5-1", 10.00, 50.00},
        {"claude-fable-5", 10.00, 50.00},
        {"claude-opus-5-5", 4.00, 20.00, 0.20},
        {"claude-opus-5", 5.00, 25.00},
        {"claude-opus-4-8", 5.00, 25.00},
        {"claude-opus-4-7", 5.00, 25.00},
        {"claude-opus-4-6", 5.00, 25.00},
        {"claude-sonnet-5-5", 2.00, 10.00, 0.10},
        {"claude-sonnet-5", 2.00, 10.00},
        {"claude-sonnet-4-6", 3.00, 15.00},
        {"claude-haiku-5-5", 0.10, 0.50},  // prompts up to 100K tokens
        {"claude-haiku-4-5", 1.00, 5.00},
    };
}

bool PriceTable::load_file(const std::string& path, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return true;  // no file: keep defaults
    std::stringstream ss;
    ss << in.rdbuf();
    const nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false);
    if (j.is_discarded() || !j.is_array()) {
        error = path + ": expected a JSON array of {\"model\", \"input\", \"output\", ...}";
        return false;
    }
    for (const auto& e : j) {
        if (!e.is_object() || !e.contains("model")) continue;
        Price p;
        p.model_prefix = e.value("model", "");
        p.input = e.value("input", 0.0);
        p.output = e.value("output", 0.0);
        p.cache_read = e.value("cache_read", -1.0);
        p.cache_write_5m = e.value("cache_write_5m", -1.0);
        p.cache_write_1h = e.value("cache_write_1h", -1.0);
        bool replaced = false;
        for (auto& existing : prices_)
            if (existing.model_prefix == p.model_prefix) { existing = p; replaced = true; }
        if (!replaced) prices_.push_back(p);
    }
    return true;
}

const Price* PriceTable::find(const std::string& model) const {
    const Price* best = nullptr;
    // Match "anthropic.claude-opus-5-5", "claude-opus-5-5[1m]", "models/gemini-x"... by searching the prefix anywhere.
    for (const auto& p : prices_) {
        const size_t at = model.find(p.model_prefix);
        if (at == std::string::npos) continue;
        if (at > 0 && model[at - 1] != '.' && model[at - 1] != '/' && model[at - 1] != ':') continue;
        if (!best || p.model_prefix.size() > best->model_prefix.size()) best = &p;
    }
    return best;
}

double PriceTable::cost(const std::string& model, const Usage& u) const {
    if (!u.known()) return -1;
    const Price* p = find(model);
    if (!p) return -1;
    const double cr = p->cache_read >= 0 ? p->cache_read : p->input * 0.10;
    const double cw5 = p->cache_write_5m >= 0 ? p->cache_write_5m : p->input * 1.25;
    const double cw1 = p->cache_write_1h >= 0 ? p->cache_write_1h : p->input * 2.00;
    const double in = u.input > 0 ? static_cast<double>(u.input) : 0.0;
    const double out = u.output > 0 ? static_cast<double>(u.output) : 0.0;
    return (in * p->input + out * p->output + u.cache_read * cr + u.cache_write_5m * cw5 + u.cache_write_1h * cw1) / 1e6;
}

}  // namespace llmtap
