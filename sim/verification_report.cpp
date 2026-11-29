#include "verification_report.hpp"

#include <algorithm>
#include <iomanip>
#include <iostream>

namespace phase1 {
namespace {

constexpr std::size_t kMaxReportedIndices = 10;

void print_index_prefix(const std::vector<std::size_t>& indices) {
    std::cout << '[';
    const auto count = std::min(indices.size(), kMaxReportedIndices);
    for (std::size_t i = 0; i < count; ++i) {
        if (i != 0) {
            std::cout << ',';
        }
        std::cout << indices[i];
    }
    if (indices.size() > count) {
        std::cout << ",...";
    }
    std::cout << ']';
}

void report_first_index_difference(const std::vector<std::size_t>& expected,
                                   const std::vector<std::size_t>& actual) {
    std::size_t position = 0;
    while (position < expected.size() && position < actual.size() &&
           expected[position] == actual[position]) {
        ++position;
    }
    if (position == expected.size() && position == actual.size()) {
        std::cerr << "  hit indices agree; query outcome expectation or cycle "
                     "alignment failed\n";
        return;
    }

    std::cerr << "  first differing hit position " << position
              << ": expected index ";
    if (position < expected.size()) {
        std::cerr << expected[position];
    } else {
        std::cerr << "<none>";
    }
    std::cerr << ", actual index ";
    if (position < actual.size()) {
        std::cerr << actual[position];
    } else {
        std::cerr << "<none>";
    }
    std::cerr << '\n';
}

}  // namespace

bool report_verification(const std::vector<Query>& queries,
                         const std::vector<QueryMatchIndices>& match_indices,
                         const SimulationMetrics& metrics) {
    if (queries.size() != match_indices.size()) {
        std::cerr << "ERROR: query and result counts do not match\n";
        return false;
    }

    std::size_t total_expected_hits = 0;
    std::size_t total_actual_hits = 0;
    std::size_t query_failures = 0;
    for (std::size_t i = 0; i < queries.size(); ++i) {
        const auto& query = queries[i];
        const auto& indices = match_indices[i];
        total_expected_hits += indices.expected.size();
        total_actual_hits += indices.actual.size();
        const bool golden_found = !indices.expected.empty();
        const bool outcome_matches = golden_found == query.expect_found;
        const bool hit_sets_match = indices.expected == indices.actual;
        const bool query_pass =
            outcome_matches && hit_sets_match && indices.cycle_mismatches == 0;

        std::cout << (query_pass ? "[PASS] " : "[FAIL] ")
                  << (indices.actual.empty() ? "[NOT FOUND] " : "[FOUND] ")
                  << query.query_id << " hits=" << indices.actual.size();
        if (query_pass) {
            std::cout << " indices=";
            print_index_prefix(indices.actual);
            std::cout << " - " << query.description << '\n';
            continue;
        }

        ++query_failures;
        std::cout << " - " << query.description << '\n'
                  << "  expected_hits=" << indices.expected.size()
                  << ", actual_hits=" << indices.actual.size()
                  << ", expected_found=" << query.expect_found
                  << ", cycle_mismatches=" << indices.cycle_mismatches
                  << '\n';
        report_first_index_difference(indices.expected, indices.actual);
    }

    const double record_checks =
        static_cast<double>(metrics.record_count) * queries.size();
    const double records_per_second =
        metrics.wall_seconds > 0.0
            ? record_checks / metrics.wall_seconds
            : 0.0;
    const double queries_per_second =
        metrics.wall_seconds > 0.0
            ? queries.size() / metrics.wall_seconds
            : 0.0;
    std::cout << std::fixed << std::setprecision(6)
              << "BENCHMARK: wall=" << metrics.wall_seconds
              << " s, records=" << metrics.record_count
              << ", queries=" << queries.size()
              << ", cycles=" << metrics.cycle_count
              << ", records/sec=" << std::setprecision(2)
              << records_per_second << " (record-query checks), queries/sec="
              << queries_per_second
              << ", matched_hits_expected=" << total_expected_hits
              << ", matched_hits_actual=" << total_actual_hits << '\n';

    if (metrics.cycle_mismatches != 0 &&
        !metrics.first_cycle_mismatch.empty()) {
        std::cerr << metrics.first_cycle_mismatch << '\n';
    }
    if (metrics.cycle_mismatches != 0 || query_failures != 0) {
        std::cerr << "FAIL: " << metrics.cycle_mismatches
                  << " cycle mismatch(es), " << query_failures
                  << " query-set failure(s) across " << metrics.cycle_count
                  << " cycles\n";
        return false;
    }

    std::cout << "PASS: all " << queries.size()
              << " query hit-index sets matched the C++ golden model across "
              << metrics.cycle_count << " clock cycles\n";
    return true;
}

}  // namespace phase1
