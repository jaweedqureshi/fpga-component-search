#pragma once

#include "record_types.hpp"

#include <array>
#include <cstdint>

namespace phase1 {

using PackedRecord = std::array<std::uint8_t, 64>;

std::uint64_t double_to_bits(double value);
double bits_to_double(std::uint64_t bits);
bool fp64_is_nan_bits(std::uint64_t bits);
bool fp64_le_bits(std::uint64_t left_bits, std::uint64_t right_bits);
PackedRecord pack_record(const Record& record);

}  // namespace phase1
