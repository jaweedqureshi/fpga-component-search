#include "golden_model.hpp"

namespace phase1 {

bool golden_match(const Record& record, const Query& query) {
    if (record.category_id != query.category_query ||
        record.sku != query.sku_query ||
        record.supplier_id != query.supplier_query) {
        return false;
    }

    for (std::size_t i = 0; i < record.mpn.size(); ++i) {
        if ((record.mpn[i] & query.mpn_mask[i]) !=
            (query.mpn_query[i] & query.mpn_mask[i])) {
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
