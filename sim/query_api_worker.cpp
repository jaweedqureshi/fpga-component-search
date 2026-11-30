#include "Vmulti_lane_engine.h"
#include "golden_model.hpp"
#include "host_dma_sim.hpp"
#include "record_codec.hpp"
#include "verilated.h"

#include <nlohmann/json.hpp>

#include <array>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef MULTI_LANES
#error "MULTI_LANES must match the Verilated NUM_LANES parameter"
#endif

namespace {

using Json = nlohmann::json;
constexpr std::size_t kLaneCount = MULTI_LANES;

std::uint64_t read_le(const phase1::PackedRecord& packed, std::size_t offset,
                      std::size_t byte_count) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < byte_count; ++i) {
        value |= static_cast<std::uint64_t>(packed[offset + i]) << (i * 8);
    }
    return value;
}

std::uint8_t hex_digit(char value) {
    if (value >= '0' && value <= '9') {
        return static_cast<std::uint8_t>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<std::uint8_t>(value - 'a' + 10);
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<std::uint8_t>(value - 'A' + 10);
    }
    throw std::runtime_error("invalid packed record hex encoding");
}

phase1::PackedRecord unpack_hex_record(const std::string& encoded) {
    if (encoded.size() != phase1::dma::kRecordBytes * 2) {
        throw std::runtime_error("packed record must contain exactly 128 hex digits");
    }
    phase1::PackedRecord packed{};
    for (std::size_t i = 0; i < packed.size(); ++i) {
        packed[i] = static_cast<std::uint8_t>(
            (hex_digit(encoded[i * 2]) << 4) | hex_digit(encoded[i * 2 + 1]));
    }
    return packed;
}

std::vector<phase1::Record> decode_records(const Json& rows) {
    if (!rows.is_array() || rows.empty() ||
        rows.size() > phase1::dma::kEngineMemoryDepth) {
        throw std::runtime_error("worker requires 1 to 50000 records");
    }
    std::vector<phase1::Record> records;
    records.reserve(rows.size());
    for (const auto& row : rows) {
        phase1::Record record;
        record.record_id = row.at("record_id").get<std::string>();
        const auto packed = unpack_hex_record(row.at("packed").get<std::string>());
        record.supplier_id = static_cast<std::uint16_t>(read_le(packed, 0, 2));
        for (std::size_t i = 0; i < record.flags.size(); ++i) {
            record.flags[i] = packed[2 + i];
        }
        record.sku = static_cast<std::uint32_t>(read_le(packed, 20, 4));
        for (std::size_t i = 0; i < record.params.size(); ++i) {
            record.params[i] = phase1::bits_to_double(
                read_le(packed, 24 + i * 8, 8));
        }
        for (std::size_t i = 0; i < record.mpn.size(); ++i) {
            record.mpn[i] = packed[48 + i];
        }
        record.category_id = static_cast<std::uint16_t>(read_le(packed, 62, 2));
        records.push_back(std::move(record));
    }
    return records;
}

template <std::size_t N>
std::array<std::uint8_t, N> decode_bytes(const Json& value,
                                         const std::string& field) {
    if (!value.is_array() || value.size() != N) {
        throw std::runtime_error(field + " has an invalid byte array");
    }
    std::array<std::uint8_t, N> result{};
    for (std::size_t i = 0; i < N; ++i) {
        const auto byte = value.at(i).get<unsigned int>();
        if (byte > 255) {
            throw std::runtime_error(field + " contains a non-byte value");
        }
        result[i] = static_cast<std::uint8_t>(byte);
    }
    return result;
}

phase1::Query decode_query(const Json& value) {
    phase1::Query query;
    query.query_id = value.at("query_id").get<std::string>();
    query.description = "HTTP demo query";
    query.category_en = value.at("category_en").get<bool>();
    query.category_query = value.at("category_query").get<std::uint16_t>();
    query.mpn_query = decode_bytes<14>(value.at("mpn_query"), "mpn_query");
    query.mpn_mask = decode_bytes<14>(value.at("mpn_mask"), "mpn_mask");
    query.param_en = value.at("param_en").get<std::array<bool, 3>>();
    for (std::size_t i = 0; i < query.param_min.size(); ++i) {
        query.param_min[i] = phase1::bits_to_double(
            value.at("param_min_bits").at(i).get<std::uint64_t>());
        query.param_max[i] = phase1::bits_to_double(
            value.at("param_max_bits").at(i).get<std::uint64_t>());
    }
    query.sku_en = value.at("sku_en").get<bool>();
    query.sku_query = value.at("sku_query").get<std::uint32_t>();
    query.flags_value =
        decode_bytes<18>(value.at("flags_value"), "flags_value");
    query.flags_mask = decode_bytes<18>(value.at("flags_mask"), "flags_mask");
    query.supplier_en = value.at("supplier_en").get<bool>();
    query.supplier_query = value.at("supplier_query").get<std::uint16_t>();
    query.dual_hit_en = value.at("dual_hit_en").get<bool>();
    query.micro_batch.clear();
    return query;
}

const char* status_name(phase1::dma::CompletionStatus status) {
    switch (status) {
        case phase1::dma::CompletionStatus::Complete:
            return "complete";
        case phase1::dma::CompletionStatus::EmptySlice:
            return "empty_slice";
        case phase1::dma::CompletionStatus::InvalidDescriptor:
            return "invalid_descriptor";
        case phase1::dma::CompletionStatus::HitFifoTooSmall:
            return "hit_fifo_too_small";
        case phase1::dma::CompletionStatus::HitFifoOverflow:
            return "hit_fifo_overflow";
        case phase1::dma::CompletionStatus::EngineTimeout:
            return "engine_timeout";
        case phase1::dma::CompletionStatus::HitSetMismatch:
            return "hit_set_mismatch";
    }
    return "unknown";
}

Json run(const Json& request) {
    const auto records = decode_records(request.at("records"));
    const auto query = decode_query(request.at("query"));
    const auto lane_count = request.at("lanes").get<std::size_t>();
    if (lane_count != kLaneCount) {
        throw std::runtime_error("worker lane count does not match request");
    }

    phase1::dma::DmaConfig config;
    config.batch_size = request.at("batch_size").get<std::uint32_t>();
    config.latency_cycles = request.at("dma_latency").get<std::uint32_t>();
    config.hit_fifo_capacity =
        request.at("hit_fifo_capacity").get<std::size_t>();

    VerilatedContext context;
    Vmulti_lane_engine dut{&context};
    phase1::dma::HostDmaSimulator simulator(dut, lane_count, config);
    const auto result = simulator.search(
        records,
        phase1::dma::QueryParameters{
            query,
            static_cast<phase1::dma::SearchMode>(
                request.at("mode").get<std::uint8_t>()),
            config.batch_size});

    std::vector<phase1::dma::HitIndexEntry> filtered_hits;
    std::vector<std::uint32_t> expected_indices;
    const auto has_prefix = request.contains("sku_prefix");
    const auto prefix =
        has_prefix ? request.at("sku_prefix").get<std::string>() : std::string{};
    const auto engine_match =
        result.completion.error.empty() &&
        (result.completion.status == phase1::dma::CompletionStatus::Complete ||
         result.completion.status == phase1::dma::CompletionStatus::EmptySlice);
    if (has_prefix) {
        for (const auto& hit : result.completion.hits) {
            if (hit.global_record_index >= records.size()) {
                throw std::runtime_error("worker returned an invalid hit index");
            }
            if (phase1::sku_prefix_match(
                    records[hit.global_record_index], prefix)) {
                filtered_hits.push_back(hit);
            }
        }
        for (std::size_t index = 0; index < records.size(); ++index) {
            if (phase1::golden_match(records[index], query) &&
                phase1::sku_prefix_match(records[index], prefix)) {
                expected_indices.push_back(
                    static_cast<std::uint32_t>(index));
            }
        }
    }
    std::vector<std::uint32_t> actual_indices;
    const auto& reported_hits =
        has_prefix ? filtered_hits : result.completion.hits;
    for (const auto& hit : reported_hits) {
        actual_indices.push_back(hit.global_record_index);
    }
    std::sort(actual_indices.begin(), actual_indices.end());
    std::sort(expected_indices.begin(), expected_indices.end());
    const bool prefix_match =
        !has_prefix || actual_indices == expected_indices;
    const bool golden_match = engine_match && prefix_match;

    Json hits = Json::array();
    for (const auto& hit : reported_hits) {
        hits.push_back({{"index", hit.global_record_index},
                        {"lane", hit.lane},
                        {"batch_index", hit.batch_index}});
    }
    auto error = result.completion.error;
    if (!prefix_match && error.empty()) {
        error = "SKU-prefix result differs from the C++ golden model";
    }
    return {{"status", status_name(result.completion.status)},
            {"error", error},
            {"golden_model_match", golden_match},
            {"hit_set_mismatches", golden_match ? 0 : 1},
            {"hits", std::move(hits)},
            {"batches_completed", result.completion.batches_completed},
            {"active_cycles", result.completion.active_cycles},
            {"compute_cycles", result.completion.compute_cycles},
            {"dma_transfer_cycles",
             result.completion.dma_transfer_cycles},
            {"dma_stall_cycles", result.completion.dma_stall_cycles},
            {"wall_cycles", result.completion.wall_cycles},
            {"fifo_high_watermark",
             result.completion.fifo_high_watermark},
            {"record_load",
             {{"descriptors", result.record_load.descriptors},
              {"transfer_cycles", result.record_load.transfer_cycles},
              {"memory_load_cycles",
               result.record_load.memory_load_cycles},
              {"stall_cycles", result.record_load.stall_cycles},
              {"overlap_cycles", result.record_load.overlap_cycles},
              {"wall_cycles", result.record_load.wall_cycles}}}};
}

}  // namespace

int main() {
    try {
        std::string line;
        if (!std::getline(std::cin, line)) {
            throw std::runtime_error("missing worker request");
        }
        std::cout << run(nlohmann::json::parse(line)).dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "demo worker error: " << error.what() << '\n';
        return 1;
    }
}
