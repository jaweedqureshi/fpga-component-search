#include "Vmulti_lane_engine.h"
#include "data_loader.hpp"
#include "host_dma_sim.hpp"
#include "verilated.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>

#ifndef MULTI_LANES
#error "MULTI_LANES must match the Verilated NUM_LANES parameter"
#endif

namespace {

constexpr std::size_t kLaneCount = MULTI_LANES;
constexpr std::size_t kMemoryDepth = 50000;

struct Options {
    std::string records_path = "data/records_components.csv";
    std::string queries_path = "data/queries.jsonl";
    std::size_t scale_gen_count = 0;
    std::uint32_t batch_size = 256;
    std::uint32_t dma_latency = 8;
    std::size_t hit_fifo_capacity = 64;
};

bool validate_descriptor_cases() {
    using phase1::dma::DmaEmptySlice;
    using phase1::dma::HostDmaSimulator;

    std::string error;
    const bool valid_range =
        HostDmaSimulator::validate_descriptor({0, 2, 0}, 128, error);
    error.clear();
    const bool rejects_unaligned =
        !HostDmaSimulator::validate_descriptor({1, 1, 0}, 128, error);
    error.clear();
    const bool rejects_unmarked_empty =
        !HostDmaSimulator::validate_descriptor({128, 0, 0}, 128, error);
    error.clear();
    const bool accepts_marked_empty =
        HostDmaSimulator::validate_descriptor(
            {128, 0, DmaEmptySlice}, 128, error);
    error.clear();
    const bool rejects_overrun =
        !HostDmaSimulator::validate_descriptor({64, 2, 0}, 128, error);
    const bool passed = valid_range && rejects_unaligned &&
                        rejects_unmarked_empty && accepts_marked_empty &&
                        rejects_overrun;
    std::cout << (passed ? "[PASS] " : "[FAIL] ")
              << "DMA descriptor validation cases="
              << "aligned, unaligned, empty, out-of-range\n";
    return passed;
}

std::size_t parse_size(const std::string& value, const std::string& option,
                       std::size_t minimum, std::size_t maximum) {
    std::size_t parsed = 0;
    const auto number = std::stoull(value, &parsed, 10);
    if (parsed != value.size() || number < minimum || number > maximum) {
        throw std::runtime_error(option + " must be between " +
                                 std::to_string(minimum) + " and " +
                                 std::to_string(maximum));
    }
    return static_cast<std::size_t>(number);
}

Options parse_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            std::cout << "Usage: " << argv[0]
                      << " [--records path] [--queries path]"
                         " [--scale-gen 1..50000] [--batch-size 1..50000]"
                         " [--dma-latency 0..1000000]"
                         " [--hit-fifo-capacity count]\n";
            std::exit(0);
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
                parse_size(value, argument, 1, kMemoryDepth);
        } else if (argument == "--batch-size") {
            options.batch_size = static_cast<std::uint32_t>(
                parse_size(value, argument, 1, kMemoryDepth));
        } else if (argument == "--dma-latency") {
            options.dma_latency = static_cast<std::uint32_t>(
                parse_size(value, argument, 0, 1000000));
        } else if (argument == "--hit-fifo-capacity") {
            options.hit_fifo_capacity =
                parse_size(value, argument, kLaneCount, 1000000);
        } else {
            throw std::runtime_error("unknown argument: " + argument);
        }
    }
    return options;
}

int run(int argc, char** argv) {
    const auto options = parse_options(argc, argv);
    if (!validate_descriptor_cases()) {
        return 1;
    }
    auto records = phase1::load_records_csv(options.records_path);
    if (options.scale_gen_count != 0) {
        records = phase1::generate_synthetic_records(
            options.scale_gen_count, records);
    }
    if (records.size() > kMemoryDepth) {
        throw std::runtime_error("record count exceeds multi-lane MEM_DEPTH");
    }
    const auto queries = phase1::load_queries_jsonl(options.queries_path);

    phase1::dma::DmaConfig config;
    config.batch_size = options.batch_size;
    config.latency_cycles = options.dma_latency;
    config.hit_fifo_capacity = options.hit_fifo_capacity;

    VerilatedContext context;
    context.commandArgs(argc, argv);
    Vmulti_lane_engine dut{&context};
    phase1::dma::HostDmaSimulator simulator(dut, kLaneCount, config);
    const auto metrics = simulator.run(records, queries);
    dut.final();
    return metrics.passed ? 0 : 1;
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
