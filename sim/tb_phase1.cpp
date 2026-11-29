#include "Vrecord_comparator.h"
#include "data_loader.hpp"
#include "golden_model.hpp"
#include "record_codec.hpp"
#include "verilated.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

struct Options {
    std::string records_path = "data/records_digikey.csv";
    std::string queries_path = "data/queries.jsonl";
    bool show_help = false;
};

struct ExpectedOutput {
    bool valid = false;
    bool match = false;
    std::size_t query_index = 0;
    std::size_t record_index = 0;
};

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
        } else {
            throw std::runtime_error("unknown argument: " + argument);
        }
    }
    return options;
}

void print_usage(const char* executable) {
    std::cout << "Usage: " << executable
              << " [--records path] [--queries path]\n"
              << "Defaults: data/records_digikey.csv and data/queries.jsonl\n";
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
           const phase1::Query& query) {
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

phase1::Query effective_rtl_query(const phase1::Record& record,
                                  const phase1::Query& query) {
    phase1::Query effective = query;
    if (effective.category_wildcard) {
        effective.category_query = record.category_id;
    }
    if (effective.supplier_wildcard) {
        effective.supplier_query = record.supplier_id;
    }

    if (effective.dual_hit) {
        const bool mpn_hit = mpn_matches(record, effective);
        const bool sku_hit = phase1::sku_matches(record, effective);
        if (mpn_hit) {
            effective.sku_query = record.sku;
        } else if (sku_hit) {
            effective.mpn_mask = {};
        } else {
            effective.sku_query = record.sku ^ 0x00000001u;
            effective.mpn_mask = {};
        }
    } else if (effective.sku_wildcard ||
               effective.sku_mask != 0xFFFFFFFFu) {
        effective.sku_query =
            phase1::sku_matches(record, effective)
                ? record.sku
                : record.sku ^ 0x00000001u;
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
                  const std::vector<phase1::Query>& queries) {
    const bool actual_valid = dut.out_valid;
    const bool actual_match = dut.out_match;
    if (actual_valid == expected.valid && actual_match == expected.match) {
        return true;
    }

    std::cerr << "RTL/golden mismatch at cycle " << cycle;
    if (expected.valid) {
        std::cerr << " for query "
                  << queries[expected.query_index].query_id << " record "
                  << records[expected.record_index].record_id;
    }
    std::cerr << ": expected valid=" << expected.valid
              << ", match=" << expected.match
              << "; got valid=" << actual_valid
              << ", match=" << actual_match << '\n';
    return false;
}

int run_simulation(int argc, char** argv) {
    const Options options = parse_options(argc, argv);
    if (options.show_help) {
        print_usage(argv[0]);
        return 0;
    }

    const auto records = phase1::load_records_csv(options.records_path);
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

    VerilatedContext context;
    context.commandArgs(argc, argv);
    Vrecord_comparator dut{&context};
    dut.rst_n = 0;
    dut.in_valid = 0;
    tick(dut);
    tick(dut);
    dut.rst_n = 1;

    std::vector<std::vector<std::string>> found_records(queries.size());
    ExpectedOutput stage1_expected;
    std::size_t cycle = 0;
    std::size_t mismatches = 0;

    const auto advance = [&](const phase1::Record* record,
                             const phase1::Query* query,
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
        if (!check_output(dut, output_expected, cycle, records, queries)) {
            ++mismatches;
        }
        if (dut.out_valid && dut.out_match) {
            found_records[output_expected.query_index].push_back(
                records[output_expected.record_index].record_id);
        }
        stage1_expected = current_expected;
    };

    for (std::size_t query_index = 0; query_index < queries.size();
         ++query_index) {
        const auto& query = queries[query_index];
        for (std::size_t record_index = 0; record_index < records.size();
             ++record_index) {
            const auto& record = records[record_index];
            const phase1::Query effective =
                effective_rtl_query(record, query);
            const ExpectedOutput current{
                true,
                phase1::golden_match(record, query),
                query_index,
                record_index,
            };
            advance(&record, &effective, current);
        }
        advance(nullptr, nullptr, ExpectedOutput{});
    }

    advance(nullptr, nullptr, ExpectedOutput{});
    dut.final();

    for (std::size_t i = 0; i < queries.size(); ++i) {
        const auto& query = queries[i];
        const bool found = !found_records[i].empty();
        const bool outcome_matches = found == query.expect_found;
        std::cout << (found ? "[FOUND] " : "[NOT FOUND] ") << query.query_id
                  << ' ' << (outcome_matches ? "[PASS]" : "[FAIL]") << ": "
                  << query.description;
        if (found) {
            std::cout << " (records:";
            for (const auto& record_id : found_records[i]) {
                std::cout << ' ' << record_id;
            }
            std::cout << ')';
        }
        std::cout << '\n';

        if (!outcome_matches) {
            std::cerr << "Query outcome mismatch for " << query.query_id
                      << ": expected "
                      << (query.expect_found ? "[FOUND]" : "[NOT FOUND]")
                      << '\n';
            ++mismatches;
        }
    }

    if (mismatches != 0) {
        std::cerr << mismatches << " mismatch(es) across " << cycle
                  << " clock cycles\n";
        return 1;
    }

    std::cout << "PASS: " << records.size() << " records, " << queries.size()
              << " queries, " << cycle
              << " clock cycles matched the C++ golden model\n";
    return 0;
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
