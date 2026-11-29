#pragma once

#include "record_types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace phase1 {

struct ApproachCSliceCase {
    std::string name;
    Query query;
    std::uint32_t slice_start;
    std::uint32_t slice_count;
};

std::vector<ApproachCSliceCase> make_approach_c_boundary_cases(
    const std::vector<Record>& records);

}  // namespace phase1
