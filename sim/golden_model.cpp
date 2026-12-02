#include "golden_model.hpp"

#include "record_codec.hpp"

#include <algorithm>

namespace phase1 {

bool sku_matches(const Record& record, const Query& query) {
    return (record.sku & query.sku_mask) ==
           (query.sku_query & query.sku_mask);
}

bool golden_match(const Record& record, const Query& query) {
    if (!query.micro_batch.empty()) {
        bool in_batch = false;
        for (const auto& record_id : query.micro_batch) {
            if (record.record_id == record_id) {
                in_batch = true;
                break;
            }
        }
        if (!in_batch) {
            return false;
        }
    }

    if (query.category_en && record.category_id != query.category_query) {
        return false;
    }
    if (query.supplier_en && record.supplier_id != query.supplier_query) {
        return false;
    }

    const bool mpn_enabled =
        std::any_of(query.mpn_mask.begin(), query.mpn_mask.end(),
                    [](std::uint8_t byte) { return byte != 0; });
    bool mpn_hit = true;
    for (std::size_t i = 0; i < record.mpn.size(); ++i) {
        if ((record.mpn[i] & query.mpn_mask[i]) !=
            (query.mpn_query[i] & query.mpn_mask[i])) {
            mpn_hit = false;
            break;
        }
    }
    const bool sku_hit = sku_matches(record, query);
    const bool sku_enabled =
        query.sku_en && query.sku_mask != 0;
    const bool part_number_match =
        query.dual_hit_en
            ? ((mpn_enabled && mpn_hit) || (sku_enabled && sku_hit))
            : (mpn_hit && (!query.sku_en || sku_hit));
    if (!part_number_match) {
        return false;
    }

    for (std::size_t i = 0; i < record.params.size(); ++i) {
        if (query.param_en[i]) {
            const auto value_bits = double_to_bits(record.params[i]);
            const auto min_bits = double_to_bits(query.param_min[i]);
            const auto max_bits = double_to_bits(query.param_max[i]);
            if (!fp64_le_bits(min_bits, value_bits) ||
                !fp64_le_bits(value_bits, max_bits)) {
                return false;
            }
        }
    }

    for (std::size_t i = 0; i < record.flags.size(); ++i) {
        if ((record.flags[i] & query.flags_mask[i]) !=
            (query.flags_value[i] & query.flags_mask[i])) {
            return false;
        }
    }
    return true;
}

}  // namespace phase1
