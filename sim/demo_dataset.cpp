#include "demo_dataset.h"

#include "data_loader.hpp"
#include "record_codec.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace phase1::demo {
namespace {

using Json = nlohmann::json;
constexpr std::size_t kMaxRecords = 100000;

std::string required_string(const Json& value, const char* field) {
    if (!value.contains(field) || !value.at(field).is_string()) {
        throw std::runtime_error(std::string(field) + " must be a string");
    }
    return value.at(field).get<std::string>();
}

std::uint64_t parse_hex(const std::string& text, const std::string& field,
                        std::size_t max_digits) {
    std::string value = text;
    if (value.rfind("0x", 0) == 0 || value.rfind("0X", 0) == 0) {
        value.erase(0, 2);
    }
    if (value.empty() || value.size() > max_digits) {
        throw std::runtime_error(field + " has an invalid hexadecimal width");
    }
    if (!std::all_of(value.begin(), value.end(), [](unsigned char digit) {
            return std::isxdigit(digit) != 0;
        })) {
        throw std::runtime_error(field + " is not valid hexadecimal");
    }
    std::size_t parsed = 0;
    const auto number = std::stoull(value, &parsed, 16);
    if (parsed != value.size()) {
        throw std::runtime_error(field + " is not valid hexadecimal");
    }
    return number;
}

std::vector<std::uint8_t> parse_hex_bytes(std::string text,
                                          std::size_t byte_count,
                                          const std::string& field) {
    if (text.rfind("0x", 0) == 0 || text.rfind("0X", 0) == 0) {
        text.erase(0, 2);
    }
    if (text.size() > byte_count * 2) {
        throw std::runtime_error(field + " exceeds its maximum width");
    }
    if (text.size() % 2 != 0) {
        text.insert(text.begin(), '0');
    }
    std::vector<std::uint8_t> bytes(byte_count, 0);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const auto source = text.size() - i - 2;
        const auto byte = parse_hex(text.substr(source, 2), field, 2);
        bytes[i / 2] = static_cast<std::uint8_t>(byte);
    }
    return bytes;
}

std::uint64_t parse_unsigned(const Json& value, const std::string& field,
                             std::uint64_t max_value) {
    std::uint64_t number = 0;
    if (value.is_number_unsigned()) {
        number = value.get<std::uint64_t>();
    } else if (value.is_number_integer()) {
        const auto signed_number = value.get<std::int64_t>();
        if (signed_number < 0) {
            throw std::runtime_error(field + " cannot be negative");
        }
        number = static_cast<std::uint64_t>(signed_number);
    } else {
        throw std::runtime_error(field + " must be a non-negative integer");
    }
    if (number > max_value) {
        throw std::runtime_error(field + " exceeds its allowed range");
    }
    return number;
}

std::uint32_t parse_sku(const Json& value) {
    if (value.is_string()) {
        return static_cast<std::uint32_t>(
            parse_hex(value.get<std::string>(), "sku", 8));
    }
    return static_cast<std::uint32_t>(
        parse_unsigned(value, "sku", std::numeric_limits<std::uint32_t>::max()));
}

double parse_parameter(const Json& value, const std::string& field) {
    if (value.is_number()) {
        return value.get<double>();
    }
    if (value.is_string()) {
        const auto token = value.get<std::string>();
        if (token.rfind("bits:", 0) == 0) {
            if (token.size() != 21) {
                throw std::runtime_error(field + " has an invalid bits: value");
            }
            return phase1::bits_to_double(
                parse_hex(token.substr(5), field, 16));
        }
    }
    throw std::runtime_error(
        field + " must be numeric or bits:<16-hex-digits>");
}

std::array<std::uint8_t, 14> parse_mpn(const std::string& value) {
    if (value.size() > 14) {
        throw std::runtime_error("mpn must contain at most 14 ASCII bytes");
    }
    std::array<std::uint8_t, 14> mpn{};
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto byte = static_cast<unsigned char>(value[i]);
        if (byte > 0x7f) {
            throw std::runtime_error("mpn must contain ASCII only");
        }
        mpn[13 - i] = byte;
    }
    return mpn;
}

phase1::Record parse_record(const Json& value) {
    if (!value.is_object()) {
        throw std::runtime_error("each JSON record must be an object");
    }
    phase1::Record record;
    record.record_id = required_string(value, "record_id");
    record.mpn = parse_mpn(required_string(value, "mpn"));
    record.sku = parse_sku(value.at("sku"));
    record.category_id = static_cast<std::uint16_t>(parse_unsigned(
        value.at("category_id"), "category_id",
        std::numeric_limits<std::uint16_t>::max()));
    record.supplier_id = static_cast<std::uint16_t>(parse_unsigned(
        value.at("supplier_id"), "supplier_id",
        std::numeric_limits<std::uint16_t>::max()));

    const auto flags =
        parse_hex_bytes(required_string(value, "flags_hex"), 18, "flags_hex");
    std::copy(flags.begin(), flags.end(), record.flags.begin());
    if (value.contains("params")) {
        const auto& params = value.at("params");
        if (!params.is_array() || params.size() != 3) {
            throw std::runtime_error("params must be an array of three values");
        }
        for (std::size_t i = 0; i < record.params.size(); ++i) {
            record.params[i] = parse_parameter(params[i], "params[" +
                                                            std::to_string(i) +
                                                            "]");
        }
    } else {
        for (std::size_t i = 0; i < record.params.size(); ++i) {
            const auto field = "param" + std::to_string(i);
            record.params[i] = parse_parameter(value.at(field), field);
        }
    }
    return record;
}

}  // namespace

void DemoDataset::load_file(const std::string& path) {
    const auto dot = path.find_last_of('.');
    const auto extension =
        dot == std::string::npos ? std::string{} : path.substr(dot);
    if (extension == ".csv") {
        set_records(phase1::load_records_csv(path));
        return;
    }
    if (extension != ".json") {
        throw std::runtime_error("dataset file must have a .csv or .json extension");
    }

    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("cannot open dataset JSON: " + path);
    }
    Json document;
    input >> document;
    const Json* rows = &document;
    std::vector<std::uint16_t> declared_categories;
    if (document.is_object() && document.contains("records")) {
        rows = &document.at("records");
        if (document.contains("categories")) {
            const auto& categories = document.at("categories");
            if (!categories.is_array()) {
                throw std::runtime_error("categories must be an array");
            }
            std::set<std::uint16_t> unique_categories;
            for (const auto& category : categories) {
                const auto& id = category.is_object()
                                     ? category.at("category_id")
                                     : category;
                const auto category_id = static_cast<std::uint16_t>(
                    parse_unsigned(id, "category_id",
                                   std::numeric_limits<std::uint16_t>::max()));
                if (!unique_categories.insert(category_id).second) {
                    throw std::runtime_error(
                        "categories contains a duplicate category_id");
                }
                declared_categories.push_back(category_id);
            }
        }
    }
    if (!rows->is_array() || rows->empty() || rows->size() > kMaxRecords) {
        throw std::runtime_error(
            "dataset JSON must contain 1 to 100000 record objects");
    }

    std::vector<phase1::Record> records;
    records.reserve(rows->size());
    for (const auto& row : *rows) {
        records.push_back(parse_record(row));
    }
    set_records(std::move(records), declared_categories);
}

void DemoDataset::generate(std::size_t count,
                           const std::string& seed_csv_path) {
    if (count == 0 || count > kMaxRecords) {
        throw std::runtime_error("generated record count must be 1 to 100000");
    }
    const auto seeds = phase1::load_records_csv(seed_csv_path);
    set_records(phase1::generate_synthetic_records(count, seeds));
}

void DemoDataset::set_records(
    std::vector<phase1::Record> records,
    const std::vector<std::uint16_t>& declared_categories) {
    if (records.empty() || records.size() > kMaxRecords) {
        throw std::runtime_error("dataset must contain 1 to 100000 records");
    }
    std::set<std::string> ids;
    for (const auto& record : records) {
        if (!ids.insert(record.record_id).second) {
            throw std::runtime_error("duplicate record_id: " + record.record_id);
        }
    }
    records_ = std::move(records);
    build_category_index(declared_categories);
}

void DemoDataset::build_category_index(
    const std::vector<std::uint16_t>& declared_categories) {
    category_slices_.clear();
    std::vector<std::uint32_t> order(records_.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = static_cast<std::uint32_t>(i);
    }
    std::stable_sort(order.begin(), order.end(),
                     [this](std::uint32_t left, std::uint32_t right) {
                         return records_[left].category_id <
                                records_[right].category_id;
                     });
    for (std::size_t start = 0; start < order.size();) {
        const auto category = records_[order[start]].category_id;
        auto end = start + 1;
        while (end < order.size() &&
               records_[order[end]].category_id == category) {
            ++end;
        }
        category_slices_.emplace(
            category, CategorySlice{static_cast<std::uint32_t>(start),
                                    static_cast<std::uint32_t>(end)});
        start = end;
    }
    for (const auto category : declared_categories) {
        if (category_slices_.find(category) != category_slices_.end()) {
            continue;
        }
        const auto insertion = std::lower_bound(
            order.begin(), order.end(), category,
            [this](std::uint32_t index, std::uint16_t value) {
                return records_[index].category_id < value;
            });
        const auto offset =
            static_cast<std::uint32_t>(std::distance(order.begin(), insertion));
        category_slices_.emplace(category, CategorySlice{offset, offset});
    }
}

const CategorySlice* DemoDataset::category_slice(
    std::uint16_t category_id) const {
    const auto found = category_slices_.find(category_id);
    return found == category_slices_.end() ? nullptr : &found->second;
}

}  // namespace phase1::demo
