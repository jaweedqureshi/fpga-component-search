#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace phase1 {

struct Record {
    std::string record_id;
    std::array<std::uint8_t, 14> mpn{};
    std::uint32_t sku = 0;
    std::uint16_t category_id = 0;
    std::uint16_t supplier_id = 0;
    std::array<std::uint8_t, 18> flags{};
    std::array<double, 3> params{};
};

struct Query {
    std::string query_id;
    std::string description;
    std::string search_mode = "A";
    std::array<std::uint8_t, 14> mpn_query{};
    std::array<std::uint8_t, 14> mpn_mask{};
    std::uint16_t category_query = 0;
    bool category_wildcard = false;
    std::array<double, 3> param_min{};
    std::array<double, 3> param_max{};
    std::uint32_t sku_query = 0;
    std::uint32_t sku_mask = 0xFFFFFFFFu;
    bool sku_wildcard = false;
    std::array<std::uint8_t, 18> flags_value{};
    std::array<std::uint8_t, 18> flags_mask{};
    std::uint16_t supplier_query = 0;
    bool supplier_wildcard = false;
    bool dual_hit = false;
    std::vector<std::string> micro_batch;
    bool expect_found = false;
};

}  // namespace phase1
