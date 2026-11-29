#pragma once

#include "record_types.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace phase1 {

std::vector<Record> load_records_csv(const std::string& path);
std::vector<Query> load_queries_jsonl(const std::string& path);
std::vector<Record> generate_synthetic_records(
    std::size_t count, const std::vector<Record>& seed_records);

}  // namespace phase1
