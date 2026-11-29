#pragma once

#include "record_types.hpp"

namespace phase1 {

bool sku_matches(const Record& record, const Query& query);
bool golden_match(const Record& record, const Query& query);

}  // namespace phase1
