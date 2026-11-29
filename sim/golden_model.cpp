#include "golden_model.hpp"

namespace phase1 {

bool sku_matches(const Record& record, const Query& query) {
    return query.sku_wildcard ||
           (record.sku & query.sku_mask) ==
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

    if (!query.category_wildcard &&
        record.category_id != query.category_query) {
        return false;
    }
    if (!query.supplier_wildcard &&
        record.supplier_id != query.supplier_query) {
        return false;
    }

    if (query.dual_hit) {
        bool mpn_hit = true;
        for (std::size_t i = 0; i < record.mpn.size(); ++i) {
            if ((record.mpn[i] & query.mpn_mask[i]) !=
                (query.mpn_query[i] & query.mpn_mask[i])) {
                mpn_hit = false;
                break;
            }
        }
        const bool sku_hit = sku_matches(record, query);
        if (!mpn_hit && !sku_hit) {
            return false;
        }
    } else {
        for (std::size_t i = 0; i < record.mpn.size(); ++i) {
            if ((record.mpn[i] & query.mpn_mask[i]) !=
                (query.mpn_query[i] & query.mpn_mask[i])) {
                return false;
            }
        }
        if (!sku_matches(record, query)) {
            return false;
        }
    }

    for (std::size_t i = 0; i < record.params.size(); ++i) {
        if (!(record.params[i] >= query.param_min[i] &&
              record.params[i] <= query.param_max[i])) {
            return false;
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
