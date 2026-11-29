#pragma once

#include "record_types.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace phase1 {

struct QueryMatchIndices {
    std::vector<std::size_t> expected;
    std::vector<std::size_t> actual;
    std::size_t cycle_mismatches = 0;
};

struct SimulationMetrics {
    std::size_t record_count = 0;
    std::size_t cycle_count = 0;
    std::size_t cycle_mismatches = 0;
    std::string first_cycle_mismatch;
    double wall_seconds = 0.0;
};

bool report_verification(const std::vector<Query>& queries,
                         const std::vector<QueryMatchIndices>& match_indices,
                         const SimulationMetrics& metrics);

}  // namespace phase1
