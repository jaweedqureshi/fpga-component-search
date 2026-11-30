#pragma once

#include "record_types.hpp"

#include <string_view>

namespace phase1 {

bool sku_matches(const Record& record, const Query& query);
bool sku_prefix_match(const Record& record, std::string_view prefix);
bool golden_match(const Record& record, const Query& query);

}  // namespace phase1
