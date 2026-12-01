// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// pricing.h - turn token usage into an estimated cost. Prices are editable (prices.json).
#pragma once

#include "exchange.h"

#include <string>
#include <vector>

namespace llmtap {

struct Price {
    std::string model_prefix;     // matched against the model id (longest prefix wins)
    double input = 0;             // USD per million tokens
    double output = 0;
    double cache_read = -1;       // -1: 10% of input
    double cache_write_5m = -1;   // -1: 125% of input
    double cache_write_1h = -1;   // -1: 200% of input
};

class PriceTable {
public:
    PriceTable();  // built-in defaults (first-party Anthropic list prices)
    // Merge a JSON file: [{"model": "gpt-x", "input": 1.0, "output": 4.0, "cache_read": 0.1}, ...].
    // Returns false (and fills error) if the file exists but is invalid.
    bool load_file(const std::string& path, std::string& error);
    const Price* find(const std::string& model) const;
    double cost(const std::string& model, const Usage& u) const;  // -1 if the model has no price
    const std::vector<Price>& prices() const { return prices_; }
    static const char* source_note();

private:
    std::vector<Price> prices_;
};

}  // namespace llmtap
