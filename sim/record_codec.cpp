#include "record_codec.hpp"

#include <cstddef>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace phase1 {
namespace {

constexpr std::size_t kSupplierOffset = 0;
constexpr std::size_t kFlagsOffset = 2;
constexpr std::size_t kSkuOffset = 20;
constexpr std::size_t kParam0Offset = 24;
constexpr std::size_t kMpnOffset = 48;
constexpr std::size_t kCategoryOffset = 62;

void store_le(PackedRecord& bytes, std::size_t offset, std::uint64_t value,
              std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
    }
}

}  // namespace

std::uint64_t double_to_bits(double value) {
    static_assert(sizeof(double) == sizeof(std::uint64_t));
    static_assert(std::numeric_limits<double>::is_iec559,
                  "The simulator requires IEEE-754 float64 doubles");
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

PackedRecord pack_record(const Record& record) {
    PackedRecord bytes{};
    store_le(bytes, kSupplierOffset, record.supplier_id, 2);
    std::memcpy(bytes.data() + kFlagsOffset, record.flags.data(),
                record.flags.size());
    store_le(bytes, kSkuOffset, record.sku, 4);
    for (std::size_t i = 0; i < record.params.size(); ++i) {
        store_le(bytes, kParam0Offset + i * 8, double_to_bits(record.params[i]),
                 8);
    }
    std::memcpy(bytes.data() + kMpnOffset, record.mpn.data(),
                record.mpn.size());
    store_le(bytes, kCategoryOffset, record.category_id, 2);
    return bytes;
}

}  // namespace phase1
