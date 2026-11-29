#pragma once

#include "record_types.hpp"

#include <array>
#include <cstdint>

namespace phase1 {

using PackedRecord = std::array<std::uint8_t, 64>;

std::uint64_t double_to_bits(double value);
PackedRecord pack_record(const Record& record);

}  // namespace phase1
