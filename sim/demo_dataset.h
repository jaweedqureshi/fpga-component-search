#pragma once

#include "record_types.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace phase1::demo {

struct CategorySlice {
    std::uint32_t start = 0;
    std::uint32_t end = 0;
};

class DemoDataset {
public:
    void load_file(const std::string& path);
    void generate(std::size_t count, const std::string& seed_csv_path);

    const std::vector<phase1::Record>& records() const { return records_; }
    const std::map<std::uint16_t, CategorySlice>& category_slices() const {
        return category_slices_;
    }
    const CategorySlice* category_slice(std::uint16_t category_id) const;
    bool loaded() const { return !records_.empty(); }

private:
    void set_records(std::vector<phase1::Record> records,
                     const std::vector<std::uint16_t>& declared_categories = {});
    void build_category_index(
        const std::vector<std::uint16_t>& declared_categories);

    std::vector<phase1::Record> records_;
    std::map<std::uint16_t, CategorySlice> category_slices_;
};

}  // namespace phase1::demo
