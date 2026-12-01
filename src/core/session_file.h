// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Chokricheikh
// llmtap - https://github.com/Chokricheikh/llmtap
//
// session_file.h - save and reload captured exchanges as JSON Lines (credentials are already masked).
#pragma once

#include "exchange.h"
#include "pricing.h"

#include <string>
#include <vector>

namespace llmtap {

std::string exchange_to_jsonl(const Exchange& e);  // one line, no trailing newline
bool save_session(const std::string& path, const std::vector<Exchange>& items, std::string& error);
// Re-parses request and response bodies, so files stay useful as llmtap's parsers improve.
bool load_session(const std::string& path, Store& store, const PriceTable& prices, std::string& error);

// "12:03:41  Claude Code  claude-opus-5-5  200  in 1.2k (+40.1k cached)  out 312  $0.0123  2.4s"
std::string one_line_summary(const Exchange& e);
std::string human_count(int64_t n);

}  // namespace llmtap
