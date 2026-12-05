#include "Vmulti_lane_engine.h"
#include "data_loader.hpp"
#include "golden_model.hpp"
#include "multi_lane_boundary_tests.hpp"
#include "record_codec.hpp"
#include "verilated.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#ifndef MULTI_LANES
#error "MULTI_LANES must match the Verilated NUM_LANES parameter"
#endif

namespace {

constexpr std::size_t kLaneCount = MULTI_LANES;
constexpr std::uint32_t kMemoryDepth = 50000;
constexpr std::uint32_t kBatchSize = 256;

struct Options {
    std::string records_path = "data/records_components.csv";
    std::string queries_path = "data/queries.jsonl";
    std::size_t scale_gen_count = 0;
    std::uint32_t batch_size = kBatchSize;
};

struct SearchResult {
    std::vector<std::uint32_t> actual;
    std::uint64_t total_cycles = 0;
    std::uint64_t active_cycles = 0;
    std::uint64_t hit_count = 0;
    std::uint32_t batches_completed = 0;
    std::string error;
};

struct ModeSummary {
    const char* name = "";
    std::size_t query_count = 0;
    std::size_t failures = 0;
    std::uint64_t cycles = 0;
    std::uint64_t active_cycles = 0;
    std::uint64_t hits = 0;
    std::uint64_t chunks = 0;
    std::uint64_t records_scanned = 0;
    double wall_seconds = 0.0;
};

std::size_t parse_bounded_count(const std::string& value,
                                const std::string& option) {
    std::size_t parsed = 0;
    const auto count = std::stoull(value, &parsed, 10);
    if (parsed != value.size() || count == 0 ||
        count > static_cast<unsigned long long>(kMemoryDepth)) {
        throw std::runtime_error(option + " must be between 1 and 50000");
    }
    return static_cast<std::size_t>(count);
}

Options parse_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument != "--records" && argument != "--queries" &&
            argument != "--scale-gen" && argument != "--batch-size") {
            throw std::runtime_error("unknown argument: " + argument);
        }
        if (i + 1 >= argc) {
            throw std::runtime_error(argument + " requires a value");
        }
        const std::string value = argv[++i];
        if (argument == "--records") {
            options.records_path = value;
        } else if (argument == "--queries") {
            options.queries_path = value;
        } else if (argument == "--scale-gen") {
            options.scale_gen_count =
                parse_bounded_count(value, "--scale-gen");
        } else {
            options.batch_size = static_cast<std::uint32_t>(
                parse_bounded_count(value, "--batch-size"));
        }
    }
    return options;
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

void tick(Vmulti_lane_engine& dut) {
    dut.clk = 0;
    dut.eval();
    dut.clk = 1;
    dut.eval();
    dut.clk = 0;
    dut.eval();
}

void drive_query(Vmulti_lane_engine& dut, const phase1::Query& query) {
    pack_wide(query.mpn_query.data(), query.mpn_query.size(), dut.mpn_query);
    pack_wide(query.mpn_mask.data(), query.mpn_mask.size(), dut.mpn_mask);
    pack_wide(query.flags_value.data(), query.flags_value.size(),
              dut.flags_value);
    pack_wide(query.flags_mask.data(), query.flags_mask.size(),
              dut.flags_mask);

    dut.category_en = query.category_en;
    dut.category_query = query.category_query;
    dut.param0_en = query.param_en[0];
    dut.param0_min = phase1::double_to_bits(query.param_min[0]);
    dut.param0_max = phase1::double_to_bits(query.param_max[0]);
    dut.param1_en = query.param_en[1];
    dut.param1_min = phase1::double_to_bits(query.param_min[1]);
    dut.param1_max = phase1::double_to_bits(query.param_max[1]);
    dut.param2_en = query.param_en[2];
    dut.param2_min = phase1::double_to_bits(query.param_min[2]);
    dut.param2_max = phase1::double_to_bits(query.param_max[2]);
    dut.sku_en = query.sku_en;
    dut.sku_query = query.sku_query;
    dut.sku_mask = query.sku_mask;
    dut.supplier_en = query.supplier_en;
    dut.supplier_query = query.supplier_query;
    dut.dual_hit_en = query.dual_hit_en;
}

void report_difference(const std::vector<std::uint32_t>& expected,
                       const std::vector<std::uint32_t>& actual) {
    std::size_t i = 0;
    while (i < expected.size() && i < actual.size() &&
           expected[i] == actual[i]) {
        ++i;
    }
    std::cerr << "    expected_hits=" << expected.size()
              << ", actual_hits=" << actual.size()
              << ", first_difference=";
    if (i < expected.size()) {
        std::cerr << "expected " << expected[i];
    } else {
        std::cerr << "expected <end>";
    }
    std::cerr << ", ";
    if (i < actual.size()) {
        std::cerr << "actual " << actual[i] << '\n';
    } else {
        std::cerr << "actual <end>\n";
    }
}

std::pair<std::uint32_t, std::uint32_t> category_slice(
    const std::vector<phase1::Record>& records,
    const phase1::Query& query) {
    if (!query.category_en) {
        return {0, static_cast<std::uint32_t>(records.size())};
    }
    const auto first = std::lower_bound(
        records.begin(), records.end(), query.category_query,
        [](const phase1::Record& record, std::uint16_t category) {
            return record.category_id < category;
        });
    const auto last = std::upper_bound(
        first, records.end(), query.category_query,
        [](std::uint16_t category, const phase1::Record& record) {
            return category < record.category_id;
        });
    return {static_cast<std::uint32_t>(first - records.begin()),
            static_cast<std::uint32_t>(last - first)};
}

std::pair<std::uint32_t, std::uint32_t> bounded_slice(
    std::uint32_t active_record_count,
    std::uint32_t slice_start,
    std::uint32_t slice_count) {
    const auto start = std::min(slice_start, active_record_count);
    const auto count =
        std::min(slice_count, active_record_count - start);
    return {start, count};
}

std::uint64_t expected_active_cycles(std::uint32_t scan_start,
                                     std::uint32_t scan_count) {
    if (scan_count == 0) {
        return 0;
    }
    return (scan_start % kLaneCount + scan_count + kLaneCount - 1) /
           kLaneCount;
}

std::uint64_t expected_total_cycles(std::uint64_t active_cycles,
                                    std::uint32_t scan_count) {
    return scan_count == 0 ? 1 : active_cycles + 4;
}

phase1::Query make_unfiltered_query() {
    phase1::Query query;
    query.query_id = "RTL-UNFILTERED";
    query.category_en = false;
    query.sku_en = false;
    query.sku_mask = 0;
    query.supplier_en = false;
    query.dual_hit_en = false;
    query.param_en.fill(false);
    query.mpn_mask.fill(0);
    query.flags_value.fill(0);
    query.flags_mask.fill(0);
    return query;
}

SearchResult run_search(Vmulti_lane_engine& dut,
                        const phase1::Query& query,
                        std::uint8_t mode,
                        std::uint32_t record_count,
                        std::uint32_t slice_start,
                        std::uint32_t slice_count,
                        std::uint32_t batch_size) {
    SearchResult result;
    dut.search_mode = mode;
    dut.active_record_count = record_count;
    dut.category_slice_start = slice_start;
    dut.category_slice_count = slice_count;
    dut.batch_size = batch_size;
    drive_query(dut, query);

    const auto [scan_start, scan_count] =
        mode == 2 ? bounded_slice(record_count, slice_start, slice_count)
                  : std::pair<std::uint32_t, std::uint32_t>{0, record_count};
    const auto groups = expected_active_cycles(scan_start, scan_count);
    const std::uint64_t cycle_limit = groups + 8;
    const auto aligned_start =
        (scan_start / kLaneCount) * kLaneCount;

    dut.start_search = 1;
    tick(dut);
    dut.start_search = 0;
    for (std::uint64_t cycle = 0; cycle < cycle_limit; ++cycle) {
        tick(dut);
        const auto valid_mask =
            static_cast<std::uint32_t>(dut.lane_out_valid);
        const auto match_mask =
            static_cast<std::uint32_t>(dut.lane_out_match);
        std::uint32_t expected_valid_mask = 0;
        if (cycle >= 2 && cycle - 2 < groups) {
            const auto group_base =
                aligned_start + static_cast<std::uint32_t>(cycle - 2) *
                                    static_cast<std::uint32_t>(kLaneCount);
            for (std::size_t lane = 0; lane < kLaneCount; ++lane) {
                const auto index =
                    group_base + static_cast<std::uint32_t>(lane);
                if (index >= scan_start &&
                    index < scan_start + scan_count) {
                    expected_valid_mask |= 1U << lane;
                }
            }
        }
        if (valid_mask != expected_valid_mask && result.error.empty()) {
            result.error = "lane out_valid mask is misaligned";
        }
        for (std::size_t lane = 0; lane < kLaneCount; ++lane) {
            const bool valid = ((valid_mask >> lane) & 1U) != 0;
            const bool match = ((match_mask >> lane) & 1U) != 0;
            if (match && !valid) {
                result.error = "lane reported a match without out_valid";
            }
            if (valid && match) {
                result.actual.push_back(dut.hit_indices[lane]);
            }
        }
        if (dut.done) {
            if (dut.busy && result.error.empty()) {
                result.error = "engine asserted done while busy";
            }
            if (dut.lane_out_valid != 0 && result.error.empty()) {
                result.error = "engine asserted done before the output drained";
            }
            if (dut.hit_count != result.actual.size() &&
                result.error.empty()) {
                result.error = "engine asserted done before hit_count settled";
            }
            tick(dut);
            if ((dut.done || dut.lane_out_valid != 0) &&
                result.error.empty()) {
                result.error = "done or lane validity was not a one-cycle result";
            }
            break;
        }
        if (cycle + 1 == cycle_limit) {
            result.error = "engine did not complete before timeout";
        }
    }
    result.total_cycles = dut.total_cycles;
    result.active_cycles = dut.active_cycles;
    result.hit_count = dut.hit_count;
    result.batches_completed = dut.batches_completed;
    return result;
}

std::vector<std::uint32_t> expected_hits(
    const std::vector<phase1::Record>& records,
    phase1::Query query,
    std::uint32_t scan_start,
    std::uint32_t scan_count) {
    query.micro_batch.clear();
    std::vector<std::uint32_t> expected;
    const auto scan_end =
        std::min<std::size_t>(records.size(), scan_start + scan_count);
    for (std::size_t index = scan_start; index < scan_end; ++index) {
        if (phase1::golden_match(records[index], query)) {
            expected.push_back(static_cast<std::uint32_t>(index));
        }
    }
    return expected;
}

bool run_mode_suite(Vmulti_lane_engine& dut,
                    const std::vector<phase1::Record>& records,
                    const std::vector<phase1::Query>& queries,
                    std::uint8_t mode,
                    const char* mode_name,
                    std::uint32_t batch_size) {
    ModeSummary summary;
    summary.name = mode_name;
    summary.query_count = queries.size();
    const auto start_time = std::chrono::steady_clock::now();
    const auto effective_batch_size =
        std::max(batch_size, static_cast<std::uint32_t>(kLaneCount));

    for (const auto& source_query : queries) {
        phase1::Query query = source_query;
        query.micro_batch.clear();

        const auto [slice_start, slice_count] =
            category_slice(records, query);
        const std::uint32_t scan_count =
            mode == 2 ? slice_count
                      : static_cast<std::uint32_t>(records.size());
        const std::uint32_t scan_start = mode == 2 ? slice_start : 0;
        const auto expected =
            expected_hits(records, query, scan_start, scan_count);
        const auto result =
            run_search(dut, query, mode,
                       static_cast<std::uint32_t>(records.size()),
                       slice_start, slice_count, batch_size);
        const auto expected_active =
            expected_active_cycles(scan_start, scan_count);
        const std::uint32_t expected_batches = mode == 1
            ? (scan_count + effective_batch_size - 1) / effective_batch_size
            : 0;

        bool query_pass = result.error.empty() && result.actual == expected;
        query_pass = query_pass && result.hit_count == result.actual.size();
        query_pass = query_pass &&
                     result.active_cycles == expected_active;
        query_pass = query_pass &&
                     result.total_cycles ==
                         expected_total_cycles(result.active_cycles,
                                               scan_count);
        query_pass = query_pass &&
                     result.batches_completed == expected_batches;

        summary.cycles += result.total_cycles;
        summary.active_cycles += result.active_cycles;
        summary.hits += result.hit_count;
        summary.chunks += result.batches_completed;
        summary.records_scanned += scan_count;
        if (!query_pass) {
            ++summary.failures;
            std::cerr << "[FAIL] lanes=" << kLaneCount
                      << " mode=" << mode_name
                      << " query=" << source_query.query_id;
            if (!result.error.empty()) {
                std::cerr << " error=" << result.error;
            }
            std::cerr << '\n';
            report_difference(expected, result.actual);
            std::cerr << "    total_cycles=" << result.total_cycles
                      << ", active_cycles=" << result.active_cycles
                      << ", hit_count=" << result.hit_count
                      << ", batches=" << result.batches_completed << '\n';
        }
    }

    summary.wall_seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                      start_time)
            .count();
    const double checks_per_second =
        summary.wall_seconds > 0
            ? summary.records_scanned / summary.wall_seconds
            : 0.0;
    const double queries_per_second =
        summary.wall_seconds > 0
            ? summary.query_count / summary.wall_seconds
            : 0.0;
    std::cout << (summary.failures == 0 ? "[PASS] " : "[FAIL] ")
              << "lanes=" << kLaneCount << " mode=" << summary.name
              << " queries=" << summary.query_count
              << " cycles=" << summary.cycles
              << " active_cycles=" << summary.active_cycles
              << " hits=" << summary.hits
              << " chunks=" << summary.chunks
              << " batch_size=" << (mode == 1 ? effective_batch_size : 0)
              << " checks/s=" << static_cast<std::uint64_t>(checks_per_second)
              << " queries/s=" << static_cast<std::uint64_t>(queries_per_second)
              << " set_mismatches=" << summary.failures << '\n';
    return summary.failures == 0;
}

bool run_approach_c_case(Vmulti_lane_engine& dut,
                         const std::vector<phase1::Record>& records,
                         const phase1::Query& query,
                         const char* case_name,
                         std::uint32_t slice_start,
                         std::uint32_t slice_count,
                         std::uint32_t batch_size) {
    const auto [effective_start, effective_count] =
        bounded_slice(static_cast<std::uint32_t>(records.size()), slice_start,
                      slice_count);
    const auto expected =
        expected_hits(records, query, effective_start, effective_count);
    const auto result =
        run_search(dut, query, 2, static_cast<std::uint32_t>(records.size()),
                   slice_start, slice_count, batch_size);
    const auto expected_active =
        expected_active_cycles(effective_start, effective_count);
    const bool passed =
        result.error.empty() && result.actual == expected &&
        result.hit_count == result.actual.size() &&
        result.active_cycles == expected_active &&
        result.total_cycles ==
            expected_total_cycles(result.active_cycles, effective_count) &&
        result.batches_completed == 0;

    std::cout << (passed ? "[PASS] " : "[FAIL] ")
              << "lanes=" << kLaneCount << " mode=C boundary="
              << case_name << " records=" << effective_count
              << " hits=" << result.hit_count
              << " active_cycles=" << result.active_cycles;
    if (!passed) {
        std::cout << " error="
                  << (result.error.empty() ? "result/counter mismatch"
                                           : result.error);
        std::cout << '\n';
        report_difference(expected, result.actual);
    } else {
        std::cout << '\n';
    }
    return passed;
}

bool run_unaligned_slice_case(Vmulti_lane_engine& dut,
                              const std::vector<phase1::Record>& records,
                              std::uint32_t batch_size) {
    const auto slice_start = static_cast<std::uint32_t>(
        records.size() > 3 ? 3 : (records.size() > 1 ? 1 : 0));
    const auto slice_count = static_cast<std::uint32_t>(
        std::min<std::size_t>(13, records.size() - slice_start));
    const auto query = make_unfiltered_query();
    const auto expected =
        expected_hits(records, query, slice_start, slice_count);
    const auto result =
        run_search(dut, query, 2, static_cast<std::uint32_t>(records.size()),
                   slice_start, slice_count, batch_size);
    const auto expected_active =
        expected_active_cycles(slice_start, slice_count);
    const bool passed =
        result.error.empty() && result.actual == expected &&
        result.hit_count == expected.size() &&
        result.active_cycles == expected_active &&
        result.total_cycles ==
            expected_total_cycles(expected_active, slice_count) &&
        result.batches_completed == 0;

    std::cout << (passed ? "[PASS] " : "[FAIL] ")
              << "lanes=" << kLaneCount
              << " mode=C boundary=unaligned-start-end"
              << " start=" << slice_start << " count=" << slice_count
              << " hits=" << result.hit_count
              << " total_cycles=" << result.total_cycles;
    if (!passed) {
        std::cout << " error="
                  << (result.error.empty() ? "result/counter mismatch"
                                           : result.error);
        std::cout << '\n';
        report_difference(expected, result.actual);
    } else {
        std::cout << '\n';
    }
    return passed;
}

bool run_batch_remainder_case(Vmulti_lane_engine& dut,
                              const std::vector<phase1::Record>& records) {
    const auto batch_size = static_cast<std::uint32_t>(kLaneCount + 1);
    const auto query = make_unfiltered_query();
    const auto record_count = static_cast<std::uint32_t>(records.size());
    const auto expected = expected_hits(records, query, 0, record_count);
    const auto result =
        run_search(dut, query, 1, record_count, 0, record_count, batch_size);
    const auto expected_active = expected_active_cycles(0, record_count);
    const auto expected_batches =
        (record_count + batch_size - 1) / batch_size;
    const bool passed =
        result.error.empty() && result.actual == expected &&
        result.hit_count == expected.size() &&
        result.active_cycles == expected_active &&
        result.total_cycles ==
            expected_total_cycles(expected_active, record_count) &&
        result.batches_completed == expected_batches;

    std::cout << (passed ? "[PASS] " : "[FAIL] ")
              << "lanes=" << kLaneCount
              << " mode=B boundary=partial-final-batch"
              << " records=" << record_count << " batch_size=" << batch_size
              << " batches=" << result.batches_completed;
    if (!passed) {
        std::cout << " error="
                  << (result.error.empty() ? "result/counter mismatch"
                                           : result.error);
        std::cout << '\n';
        report_difference(expected, result.actual);
    } else {
        std::cout << '\n';
    }
    return passed;
}

int run(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--help" ||
            std::string(argv[i]) == "-h") {
            std::cout << "Usage: " << argv[0]
                      << " [--records path] [--queries path]"
                         " [--scale-gen count] [--batch-size records]\n";
            return 0;
        }
    }
    options = parse_options(argc, argv);

    auto records = phase1::load_records_csv(options.records_path);
    if (options.scale_gen_count != 0) {
        records =
            phase1::generate_synthetic_records(options.scale_gen_count, records);
    }
    if (records.size() > kMemoryDepth) {
        throw std::runtime_error("record count exceeds multi-lane MEM_DEPTH");
    }
    const auto queries = phase1::load_queries_jsonl(options.queries_path);

    std::unordered_set<std::string> ids;
    std::vector<phase1::Record> stored;
    stored.reserve(records.size());
    for (std::size_t i = 0; i < records.size(); ++i) {
        if (!ids.insert(records[i].record_id).second) {
            throw std::runtime_error("duplicate record_id: " +
                                     records[i].record_id);
        }
        stored.push_back(records[i]);
    }
    std::stable_sort(stored.begin(), stored.end(),
                     [](const phase1::Record& left,
                        const phase1::Record& right) {
                         return left.category_id < right.category_id;
                     });

    VerilatedContext context;
    context.commandArgs(argc, argv);
    Vmulti_lane_engine dut{&context};
    dut.rst_n = 0;
    dut.load_en = 0;
    dut.start_search = 0;
    tick(dut);
    tick(dut);
    dut.rst_n = 1;

    for (std::size_t i = 0; i < stored.size(); ++i) {
        const auto packed = phase1::pack_record(stored[i]);
        pack_wide(packed.data(), packed.size(), dut.load_data);
        dut.load_index = static_cast<std::uint32_t>(i);
        dut.load_en = 1;
        tick(dut);
    }
    dut.load_en = 0;
    tick(dut);

    bool passed = true;
    const std::array<std::pair<std::uint8_t, const char*>, 3> modes{{
        {0, "A"}, {1, "B"}, {2, "C"}}};
    for (const auto& mode : modes) {
        passed = run_mode_suite(dut, stored, queries, mode.first, mode.second,
                                options.batch_size) &&
                 passed;
    }
    passed = run_unaligned_slice_case(dut, stored, options.batch_size) &&
             passed;
    passed = run_batch_remainder_case(dut, stored) && passed;
    for (const auto& test_case :
         phase1::make_approach_c_boundary_cases(stored)) {
        passed = run_approach_c_case(
                     dut, stored, test_case.query, test_case.name.c_str(),
                     test_case.slice_start, test_case.slice_count,
                     options.batch_size) &&
                 passed;
    }
    dut.final();
    return passed ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "ERROR: " << error.what() << '\n';
        return 1;
    }
}
