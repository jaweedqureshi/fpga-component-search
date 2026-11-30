#include "golden_model.hpp"

#include "record_codec.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace phase1 {

bool sku_matches(const Record& record, const Query& query) {
    return record.sku == query.sku_query;
}

bool sku_prefix_match(const Record& record, std::string_view prefix) {
    if (prefix.empty() || prefix.size() > 8 ||
        !std::all_of(prefix.begin(), prefix.end(), [](unsigned char digit) {
            return std::isxdigit(digit) != 0;
        })) {
        throw std::invalid_argument("SKU prefix must contain 1 to 8 hex digits");
    }

    constexpr char digits[] = "0123456789abcdef";
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const auto shift = static_cast<unsigned int>((7 - i) * 4);
        const auto nibble =
            static_cast<std::size_t>((record.sku >> shift) & 0x0F);
        if (digits[nibble] != static_cast<char>(
                                  std::tolower(static_cast<unsigned char>(
                                      prefix[i])))) {
            return false;
        }
    }
    return true;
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
    const bool part_number_match =
        query.dual_hit_en
            ? ((mpn_enabled && mpn_hit) || (query.sku_en && sku_hit))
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
