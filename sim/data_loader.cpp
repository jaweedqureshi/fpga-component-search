#include "data_loader.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace phase1 {
namespace {

using Json = nlohmann::json;

std::string trim(std::string value) {
    const auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    value.erase(value.begin(),
                std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(),
                value.end());
    return value;
}

std::vector<std::string> parse_csv_row(const std::string& line) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;

    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (quoted) {
            if (ch == '"' && i + 1 < line.size() && line[i + 1] == '"') {
                field.push_back('"');
                ++i;
            } else if (ch == '"') {
                quoted = false;
            } else {
                field.push_back(ch);
            }
        } else if (ch == ',') {
            fields.push_back(trim(field));
            field.clear();
        } else if (ch == '"' && field.empty()) {
            quoted = true;
        } else {
            field.push_back(ch);
        }
    }
    if (quoted) {
        throw std::runtime_error("unterminated quoted CSV field");
    }
    fields.push_back(trim(field));
    return fields;
}

std::uint64_t parse_decimal(const std::string& text, const std::string& field) {
    const std::string value = trim(text);
    std::size_t parsed = 0;
    const auto result = std::stoull(value, &parsed, 10);
    if (parsed != value.size()) {
        throw std::runtime_error("invalid decimal value for " + field +
                                 ": " + value);
    }
    return result;
}

std::vector<std::uint8_t> parse_hex_bytes(std::string value,
                                          std::size_t byte_count,
                                          const std::string& field,
                                          bool most_significant_first = false) {
    value = trim(value);
    if (value.size() >= 2 && value[0] == '0' &&
        (value[1] == 'x' || value[1] == 'X')) {
        value.erase(0, 2);
    }
    if (value.size() > byte_count * 2) {
        throw std::runtime_error(field + " exceeds " +
                                 std::to_string(byte_count * 8) + " bits");
    }
    if (value.size() % 2 != 0) {
        value.insert(value.begin(), '0');
    }

    std::vector<std::uint8_t> bytes(byte_count, 0);
    for (std::size_t i = 0; i < value.size(); i += 2) {
        const std::size_t source =
            most_significant_first ? i : value.size() - i - 2;
        const std::string pair = value.substr(source, 2);
        std::size_t parsed = 0;
        const auto byte = std::stoul(pair, &parsed, 16);
        if (parsed != pair.size()) {
            throw std::runtime_error("invalid hexadecimal value for " + field +
                                     ": " + value);
        }
        const std::size_t destination =
            most_significant_first ? byte_count - 1 - i / 2 : i / 2;
        bytes[destination] = static_cast<std::uint8_t>(byte);
    }
    return bytes;
}

std::array<std::uint8_t, 14> parse_mpn_mask(const std::string& value) {
    const auto bytes = parse_hex_bytes(value, 14, "mpn_mask", true);
    std::array<std::uint8_t, 14> result{};
    std::copy(bytes.begin(), bytes.end(), result.begin());
    return result;
}

template <std::size_t N>
std::array<std::uint8_t, N> hex_array(const std::string& value,
                                      const std::string& field) {
    const auto bytes = parse_hex_bytes(value, N, field);
    std::array<std::uint8_t, N> result{};
    std::copy(bytes.begin(), bytes.end(), result.begin());
    return result;
}

std::array<std::uint8_t, 14> parse_mpn(const std::string& value,
                                      const std::string& field) {
    if (value.size() > 14) {
        throw std::runtime_error(field + " must be at most 14 ASCII bytes");
    }
    std::array<std::uint8_t, 14> packed{};
    for (std::size_t i = 0; i < value.size(); ++i) {
        const auto ch = static_cast<unsigned char>(value[i]);
        if (ch > 0x7f) {
            throw std::runtime_error(field + " must contain ASCII only");
        }
        packed[13 - i] = ch;
    }
    return packed;
}

std::uint16_t json_u16(const Json& object, const char* key) {
    const auto& value = object.at(key);
    if (!value.is_number_integer() && !value.is_number_unsigned()) {
        throw std::runtime_error(std::string(key) + " must be an integer");
    }
    std::uint64_t number = 0;
    if (value.is_number_unsigned()) {
        number = value.get<std::uint64_t>();
    } else {
        const auto signed_number = value.get<std::int64_t>();
        if (signed_number < 0) {
            throw std::runtime_error(std::string(key) + " cannot be negative");
        }
        number = static_cast<std::uint64_t>(signed_number);
    }
    if (number > std::numeric_limits<std::uint16_t>::max()) {
        throw std::runtime_error(std::string(key) + " exceeds 16 bits");
    }
    return static_cast<std::uint16_t>(number);
}

std::uint32_t json_hex_u32(const Json& object, const char* key) {
    const auto& value = object.at(key);
    if (!value.is_string()) {
        throw std::runtime_error(std::string(key) + " must be a hex string");
    }
    const auto bytes = parse_hex_bytes(value.get<std::string>(), 4, key);
    std::uint32_t result = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        result |= static_cast<std::uint32_t>(bytes[i]) << (i * 8);
    }
    return result;
}

bool json_wildcard(const Json& object, const char* key,
                   const std::string& wildcard) {
    if (!object.contains(key)) {
        return false;
    }
    const auto& value = object.at(key);
    return value.is_string() &&
           (value.get<std::string>() == wildcard ||
            value.get<std::string>() == "unknown" ||
            value.get<std::string>() == "*");
}

std::string json_string(const Json& object, const char* key) {
    const auto& value = object.at(key);
    if (!value.is_string()) {
        throw std::runtime_error(std::string(key) + " must be a string");
    }
    return value.get<std::string>();
}

double json_double(const Json& object, const std::string& key) {
    const auto& value = object.at(key);
    if (!value.is_number()) {
        throw std::runtime_error(key + " must be numeric");
    }
    return value.get<double>();
}

}  // namespace

std::vector<Record> load_records_csv(const std::string& path) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("cannot open records CSV: " + path);
    }

    const std::vector<std::string> expected_header{
        "record_id", "mpn", "sku", "category_id", "supplier_id",
        "flags_hex", "param0", "param1", "param2"};
    std::string line;
    if (!std::getline(input, line)) {
        throw std::runtime_error("records CSV is empty: " + path);
    }
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    if (parse_csv_row(line) != expected_header) {
        throw std::runtime_error("records CSV has an unexpected header: " +
                                 path);
    }

    std::vector<Record> records;
    std::size_t line_number = 1;
    while (std::getline(input, line)) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (trim(line).empty()) {
            continue;
        }
        try {
            const auto fields = parse_csv_row(line);
            if (fields.size() != expected_header.size()) {
                throw std::runtime_error("expected 9 columns");
            }
            Record record;
            record.record_id = fields[0];
            record.mpn = parse_mpn(fields[1], "mpn");
            const auto sku = parse_hex_bytes(fields[2], 4, "sku");
            for (std::size_t i = 0; i < sku.size(); ++i) {
                record.sku |= static_cast<std::uint32_t>(sku[i]) << (i * 8);
            }
            const auto category = parse_decimal(fields[3], "category_id");
            const auto supplier = parse_decimal(fields[4], "supplier_id");
            if (category > std::numeric_limits<std::uint16_t>::max() ||
                supplier > std::numeric_limits<std::uint16_t>::max()) {
                throw std::runtime_error("category_id/supplier_id exceeds 16 bits");
            }
            record.category_id = static_cast<std::uint16_t>(category);
            record.supplier_id = static_cast<std::uint16_t>(supplier);
            record.flags = hex_array<18>(fields[5], "flags_hex");
            for (std::size_t i = 0; i < record.params.size(); ++i) {
                std::size_t parsed = 0;
                record.params[i] = std::stod(fields[6 + i], &parsed);
                if (parsed != fields[6 + i].size()) {
                    throw std::runtime_error("invalid floating parameter");
                }
            }
            records.push_back(std::move(record));
        } catch (const std::exception& error) {
            throw std::runtime_error(path + ":" + std::to_string(line_number) +
                                     ": " + error.what());
        }
    }
    if (records.empty()) {
        throw std::runtime_error("records CSV contains no records: " + path);
    }
    return records;
}

std::vector<Record> generate_synthetic_records(
    std::size_t count, const std::vector<Record>& seed_records) {
    if (count == 0) {
        throw std::runtime_error("synthetic record count must be greater than 0");
    }
    if (seed_records.empty()) {
        throw std::runtime_error("cannot generate records without seed records");
    }

    std::unordered_set<std::string> used_ids;
    for (const auto& record : seed_records) {
        used_ids.insert(record.record_id);
    }

    std::vector<Record> records;
    records.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        Record record = seed_records[i % seed_records.size()];
        if (i >= seed_records.size()) {
            std::ostringstream record_id;
            record_id << "SYN" << std::setw(8) << std::setfill('0') << i;
            while (!used_ids.insert(record_id.str()).second) {
                record_id << 'X';
            }
            record.record_id = record_id.str();
        }
        records.push_back(std::move(record));
    }
    return records;
}

std::vector<Query> load_queries_jsonl(const std::string& path) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("cannot open query JSONL: " + path);
    }

    std::vector<Query> queries;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        if (trim(line).empty()) {
            continue;
        }
        try {
            const Json json = Json::parse(line);
            Query query;
            query.query_id = json_string(json, "query_id");
            query.description = json_string(json, "description");
            if (json.contains("search_mode") &&
                json.at("search_mode").is_string()) {
                query.search_mode = json.at("search_mode").get<std::string>();
            }
            query.category_wildcard =
                json_wildcard(json, "category_query", "wildcard");
            if (!query.category_wildcard) {
                query.category_query = json_u16(json, "category_query");
            }
            query.supplier_wildcard =
                json_wildcard(json, "supplier_query", "wildcard");
            if (!query.supplier_wildcard) {
                query.supplier_query = json_u16(json, "supplier_query");
            }
            query.sku_wildcard =
                json_wildcard(json, "sku_query", "wildcard");
            if (query.sku_wildcard) {
                query.sku_mask = 0;
            } else {
                query.sku_query = json_hex_u32(json, "sku_query");
                if (json.contains("sku_mask")) {
                    query.sku_mask = json_hex_u32(json, "sku_mask");
                }
            }
            query.mpn_query = parse_mpn(json_string(json, "mpn_query"),
                                        "mpn_query");
            query.mpn_mask = parse_mpn_mask(json_string(json, "mpn_mask"));
            query.flags_value =
                hex_array<18>(json_string(json, "flags_value"), "flags_value");
            query.flags_mask =
                hex_array<18>(json_string(json, "flags_mask"), "flags_mask");
            for (std::size_t i = 0; i < query.param_min.size(); ++i) {
                const std::string index = std::to_string(i);
                query.param_min[i] = json_double(json, "param" + index + "_min");
                query.param_max[i] = json_double(json, "param" + index + "_max");
                if (query.param_min[i] > query.param_max[i]) {
                    throw std::runtime_error("param" + index +
                                             " minimum exceeds maximum");
                }
            }
            const auto& expect_found = json.at("expect_found");
            if (!expect_found.is_boolean()) {
                throw std::runtime_error("expect_found must be boolean");
            }
            query.expect_found = expect_found.get<bool>();
            if (json.contains("dual_hit")) {
                if (!json.at("dual_hit").is_boolean()) {
                    throw std::runtime_error("dual_hit must be boolean");
                }
                query.dual_hit = json.at("dual_hit").get<bool>();
            }
            if (json.contains("micro_batch")) {
                if (!json.at("micro_batch").is_array()) {
                    throw std::runtime_error("micro_batch must be an array");
                }
                for (const auto& id : json.at("micro_batch")) {
                    if (!id.is_string()) {
                        throw std::runtime_error(
                            "micro_batch entries must be strings");
                    }
                    query.micro_batch.push_back(id.get<std::string>());
                }
            }
            queries.push_back(std::move(query));
        } catch (const std::exception& error) {
            throw std::runtime_error(path + ":" + std::to_string(line_number) +
                                     ": " + error.what());
        }
    }
    if (queries.empty()) {
        throw std::runtime_error("query JSONL contains no queries: " + path);
    }
    return queries;
}

}  // namespace phase1
