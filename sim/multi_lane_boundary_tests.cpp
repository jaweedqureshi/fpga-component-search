#include "multi_lane_boundary_tests.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace phase1 {
namespace {

Query unfiltered_query(const std::string& query_id,
                       bool category_en,
                       std::uint16_t category) {
    Query query;
    query.query_id = query_id;
    query.description = "Approach C boundary test";
    query.category_en = category_en;
    query.category_query = category;
    query.sku_en = false;
    query.supplier_en = false;
    query.dual_hit_en = false;
    query.param_en.fill(false);
    query.mpn_mask.fill(0);
    query.flags_value.fill(0);
    query.flags_mask.fill(0);
    return query;
}

std::uint32_t find_category_start(const std::vector<Record>& records,
                                  std::uint16_t category) {
    const auto first = std::lower_bound(
        records.begin(), records.end(), category,
        [](const Record& record, std::uint16_t category_id) {
            return record.category_id < category_id;
        });
    return static_cast<std::uint32_t>(first - records.begin());
}

}  // namespace

std::vector<ApproachCSliceCase> make_approach_c_boundary_cases(
    const std::vector<Record>& records) {
    if (records.empty()) {
        throw std::invalid_argument(
            "Approach C boundary tests require at least one record");
    }

    std::array<bool, 65536> category_present{};
    for (const auto& record : records) {
        category_present[record.category_id] = true;
    }
    const auto missing_category = std::find(category_present.begin(),
                                            category_present.end(), false);
    if (missing_category == category_present.end()) {
        throw std::invalid_argument(
            "Approach C empty-slice test requires an absent category");
    }
    const auto missing_category_id = static_cast<std::uint16_t>(
        missing_category - category_present.begin());
    const auto empty_start =
        find_category_start(records, missing_category_id);

    const auto single_index =
        static_cast<std::uint32_t>(records.size() / 2);
    const auto last_index =
        static_cast<std::uint32_t>(records.size() - 1);

    return {
        {"empty-category-slice",
         unfiltered_query("C-EMPTY", true, missing_category_id),
         empty_start, 0},
        {"single-record-slice",
         unfiltered_query("C-SINGLE", true,
                          records[single_index].category_id),
         single_index, 1},
        {"category-disabled-full-sweep",
         unfiltered_query("C-WILDCARD", false, 0), 0,
         static_cast<std::uint32_t>(records.size())},
        {"slice-clamped-to-active-range",
         unfiltered_query("C-CLAMPED", true,
                          records[last_index].category_id),
         last_index, std::numeric_limits<std::uint32_t>::max()},
    };
}

}  // namespace phase1
