#pragma once

#include "record_types.hpp"

#include <string>
#include <vector>

namespace phase1 {

std::vector<Record> load_records_csv(const std::string& path);
std::vector<Query> load_queries_jsonl(const std::string& path);

}  // namespace phase1
