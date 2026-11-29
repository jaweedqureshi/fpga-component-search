#include "Vrecord_comparator.h"
#include "data_loader.hpp"
#include "golden_model.hpp"
#include "record_codec.hpp"
#include "verification_report.hpp"
#include "verilated.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

struct Options {
    std::string records_path = "data/records_components.csv";
    std::string queries_path = "data/queries.jsonl";
    std::size_t scale_gen_count = 0;
    bool show_help = false;
};

struct ExpectedOutput {
    bool valid = false;
    bool match = false;
    std::size_t query_index = 0;
    std::size_t record_index = 0;
};

struct RtlInputs {
    std::array<std::uint8_t, 14> mpn_query{};
    std::array<std::uint8_t, 14> mpn_mask{};
    std::uint16_t category_query = 0;
    std::array<double, 3> param_min{};
    std::array<double, 3> param_max{};
    std::uint32_t sku_query = 0;
    std::array<std::uint8_t, 18> flags_value{};
    std::array<std::uint8_t, 18> flags_mask{};
    std::uint16_t supplier_query = 0;
};

std::size_t parse_record_count(const std::string& value) {
    if (value.empty() ||
        !std::all_of(value.begin(), value.end(), [](unsigned char ch) {
            return ch >= '0' && ch <= '9';
        })) {
        throw std::runtime_error("--scale-gen requires a positive record count");
    }
    std::size_t parsed = 0;
    const auto count = std::stoull(value, &parsed, 10);
    const auto size_count = static_cast<std::size_t>(count);
    if (parsed != value.size() || count == 0 ||
        static_cast<unsigned long long>(size_count) != count) {
        throw std::runtime_error("--scale-gen requires a positive record count");
    }
    return size_count;
}

Options parse_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            options.show_help = true;
        } else if (argument == "--records" || argument == "--queries") {
            if (i + 1 >= argc) {
                throw std::runtime_error(argument + " requires a path");
            }
            const std::string value = argv[++i];
            if (argument == "--records") {
                options.records_path = value;
            } else {
                options.queries_path = value;
            }
        } else if (argument == "--scale-gen") {
            if (i + 1 >= argc) {
                throw std::runtime_error(argument + " requires a count");
            }
            options.scale_gen_count = parse_record_count(argv[++i]);
        } else {
            throw std::runtime_error("unknown argument: " + argument);
        }
    }
    return options;
}

void print_usage(const char* executable) {
    std::cout << "Usage: " << executable
              << " [--records path] [--queries path] [--scale-gen count]\n"
              << "Defaults: data/records_components.csv and data/queries.jsonl\n"
              << "--scale-gen repeats records from --records (the default CSV)\n";
}

template <std::size_t N>
void pack_wide(const std::uint8_t* bytes, std::size_t byte_count,
               VlWide<N>& words) {
    for (std::size_t i = 0; i < N; ++i) {
        words[i] = 0;
    }
    for (std::size_t i = 0; i < byte_count; ++i) {
        words[i / 4] |=
            static_cast<std::uint32_t>(bytes[i]) << ((i % 4) * 8);
    }
}

void drive(Vrecord_comparator& dut, const phase1::Record& record,
           const RtlInputs& query) {
    const auto packed_record = phase1::pack_record(record);
    pack_wide(packed_record.data(), packed_record.size(), dut.record_data);
    pack_wide(query.mpn_query.data(), query.mpn_query.size(), dut.mpn_query);
    pack_wide(query.mpn_mask.data(), query.mpn_mask.size(), dut.mpn_mask);
    pack_wide(query.flags_value.data(), query.flags_value.size(),
              dut.flags_value);
    pack_wide(query.flags_mask.data(), query.flags_mask.size(), dut.flags_mask);

    dut.category_query = query.category_query;
    dut.param0_min = phase1::double_to_bits(query.param_min[0]);
    dut.param0_max = phase1::double_to_bits(query.param_max[0]);
    dut.param1_min = phase1::double_to_bits(query.param_min[1]);
    dut.param1_max = phase1::double_to_bits(query.param_max[1]);
    dut.param2_min = phase1::double_to_bits(query.param_min[2]);
    dut.param2_max = phase1::double_to_bits(query.param_max[2]);
    dut.sku_query = query.sku_query;
    dut.supplier_query = query.supplier_query;
    dut.in_valid = 1;
}

bool mpn_matches(const phase1::Record& record, const phase1::Query& query) {
    for (std::size_t i = 0; i < record.mpn.size(); ++i) {
        if ((record.mpn[i] & query.mpn_mask[i]) !=
            (query.mpn_query[i] & query.mpn_mask[i])) {
            return false;
        }
    }
    return true;
}

RtlInputs effective_rtl_query(const phase1::Record& record,
                               const phase1::Query& query) {
    RtlInputs effective{
        query.mpn_query, query.mpn_mask, query.category_query, query.param_min,
        query.param_max, query.sku_query, query.flags_value, query.flags_mask,
        query.supplier_query};
    if (query.category_wildcard) {
        effective.category_query = record.category_id;
    }
    if (query.supplier_wildcard) {
        effective.supplier_query = record.supplier_id;
    }

    if (query.dual_hit) {
        const bool mpn_hit = mpn_matches(record, query);
        const bool sku_hit = phase1::sku_matches(record, query);
        if (mpn_hit) {
            effective.sku_query = record.sku;
        } else if (sku_hit) {
            effective.mpn_mask = {};
        } else {
            effective.sku_query = record.sku ^ 0x00000001u;
            effective.mpn_mask = {};
        }
    } else if (query.sku_wildcard || query.sku_mask != 0xFFFFFFFFu) {
        effective.sku_query =
            phase1::sku_matches(record, query)
                ? record.sku
                : record.sku ^ 0x00000001u;
    }
    if (!query.micro_batch.empty() &&
        std::find(query.micro_batch.begin(), query.micro_batch.end(),
                  record.record_id) == query.micro_batch.end()) {
        effective.sku_query = record.sku ^ 0x00000001u;
        effective.mpn_mask = {};
    }
    return effective;
}

void tick(Vrecord_comparator& dut) {
    dut.clk = 0;
    dut.eval();
    dut.clk = 1;
    dut.eval();
    dut.clk = 0;
    dut.eval();
}

bool check_output(const Vrecord_comparator& dut,
                  const ExpectedOutput& expected, std::size_t cycle,
                  const std::vector<phase1::Record>& records,
                  const std::vector<phase1::Query>& queries,
                  std::string& mismatch_detail) {
    const bool actual_valid = dut.out_valid;
    const bool actual_match = dut.out_match;
    if (actual_valid == expected.valid && actual_match == expected.match) {
        return true;
    }

    std::ostringstream detail;
    detail << "RTL/golden mismatch at cycle " << cycle;
    if (expected.valid) {
        detail << " for query "
               << queries[expected.query_index].query_id << " record index "
               << expected.record_index << " ("
               << records[expected.record_index].record_id << ')';
    }
    detail << ": expected valid=" << expected.valid
           << ", match=" << expected.match << "; got valid=" << actual_valid
           << ", match=" << actual_match;
    mismatch_detail = detail.str();
    return false;
}

int run_simulation(int argc, char** argv) {
    const Options options = parse_options(argc, argv);
    if (options.show_help) {
        print_usage(argv[0]);
        return 0;
    }

    auto records = phase1::load_records_csv(options.records_path);
    if (options.scale_gen_count != 0) {
        records =
            phase1::generate_synthetic_records(options.scale_gen_count, records);
    }
    const auto queries = phase1::load_queries_jsonl(options.queries_path);

    std::unordered_set<std::string> record_ids;
    for (const auto& record : records) {
        if (!record_ids.insert(record.record_id).second) {
            throw std::runtime_error("duplicate record_id: " + record.record_id);
        }
    }
    std::unordered_set<std::string> query_ids;
    for (const auto& query : queries) {
        if (!query_ids.insert(query.query_id).second) {
            throw std::runtime_error("duplicate query_id: " + query.query_id);
        }
    }

    std::vector<phase1::QueryMatchIndices> match_indices(queries.size());
    ExpectedOutput stage1_expected;
    std::size_t cycle = 0;
    std::size_t cycle_mismatches = 0;
    std::string first_cycle_mismatch;

    VerilatedContext context;
    context.commandArgs(argc, argv);
    Vrecord_comparator dut{&context};
    const auto simulation_start = std::chrono::steady_clock::now();
    dut.rst_n = 0;
    dut.in_valid = 0;
    tick(dut);
    tick(dut);
    dut.rst_n = 1;

    const auto advance = [&](const phase1::Record* record,
                             const RtlInputs* query,
                             const ExpectedOutput& current_expected) {
        if (record != nullptr && query != nullptr) {
            drive(dut, *record, *query);
        } else {
            dut.in_valid = 0;
        }

        // The output register receives the old stage-1 result on this edge.
        const ExpectedOutput output_expected = stage1_expected;
        tick(dut);
        ++cycle;
        std::string mismatch_detail;
        if (!check_output(dut, output_expected, cycle, records, queries,
                          mismatch_detail)) {
            ++cycle_mismatches;
            if (output_expected.valid) {
                ++match_indices[output_expected.query_index].cycle_mismatches;
            }
            if (first_cycle_mismatch.empty()) {
                first_cycle_mismatch = std::move(mismatch_detail);
            }
        }
        if (output_expected.valid && dut.out_valid && dut.out_match) {
            match_indices[output_expected.query_index].actual.push_back(
                output_expected.record_index);
        }
        stage1_expected = current_expected;
    };

    for (std::size_t query_index = 0; query_index < queries.size();
         ++query_index) {
        const auto& query = queries[query_index];
        for (std::size_t record_index = 0; record_index < records.size();
             ++record_index) {
            const auto& record = records[record_index];
            const RtlInputs effective =
                effective_rtl_query(record, query);
            const bool golden_match =
                phase1::golden_match(record, query);
            if (golden_match) {
                match_indices[query_index].expected.push_back(record_index);
            }
            const ExpectedOutput current{
                true,
                golden_match,
                query_index,
                record_index,
            };
            advance(&record, &effective, current);
        }
        advance(nullptr, nullptr, ExpectedOutput{});
    }

    advance(nullptr, nullptr, ExpectedOutput{});
    dut.final();

    const double wall_seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                      simulation_start)
            .count();
    const phase1::SimulationMetrics metrics{
        records.size(), cycle, cycle_mismatches, std::move(first_cycle_mismatch),
        wall_seconds};
    return phase1::report_verification(queries, match_indices, metrics) ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run_simulation(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "ERROR: " << error.what() << '\n';
        return 1;
    }
}
