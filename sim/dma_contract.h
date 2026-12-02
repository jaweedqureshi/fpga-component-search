#pragma once

#include "record_types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace phase1::dma {

// DMA offsets address a host buffer of packed 64-byte records. The engine has
// no in-flight output-ready signal, so the receiver must accept at least one
// full lane's hit vector per cycle and drain hits continuously. Dispatch is
// backpressured between queries while completion entries are transferred.
constexpr std::size_t kRecordBytes = 64;
constexpr std::uint32_t kEngineMemoryDepth = 100000;

enum class SearchMode : std::uint8_t {
    FullSweep = 0,
    MicroBatch = 1,
    CategorySlice = 2
};

enum DmaDescriptorFlag : std::uint32_t {
    DmaFirst = 1U << 0,
    DmaLast = 1U << 1,
    DmaEmptySlice = 1U << 2,
    DmaCategorySorted = 1U << 3
};

struct QueryParameters {
    phase1::Query criteria;
    SearchMode mode = SearchMode::FullSweep;
    std::uint32_t batch_size = 256;
};

struct DmaDescriptor {
    // Must be 64-byte aligned. Zero records require DmaEmptySlice; descriptors
    // extending past the host buffer are rejected with an explicit error.
    std::uint64_t host_offset_bytes = 0;
    std::uint32_t record_count = 0;
    std::uint32_t flags = 0;
};

enum class CompletionStatus : std::uint8_t {
    Complete,
    EmptySlice,
    InvalidDescriptor,
    HitFifoTooSmall,
    HitFifoOverflow,
    EngineTimeout,
    HitSetMismatch
};

struct HitIndexEntry {
    std::uint32_t global_record_index = 0;
    std::uint16_t lane = 0;
    std::uint32_t batch_index = 0;
};

struct DmaCompletion {
    std::string query_id;
    CompletionStatus status = CompletionStatus::Complete;
    std::string error;
    std::vector<HitIndexEntry> hits;
    std::uint32_t batches_completed = 0;
    std::uint64_t active_cycles = 0;
    std::uint64_t compute_cycles = 0;
    std::uint64_t dma_transfer_cycles = 0;
    std::uint64_t dma_stall_cycles = 0;
    std::uint64_t wall_cycles = 0;
    std::size_t fifo_high_watermark = 0;
};

struct DmaConfig {
    std::uint32_t batch_size = 256;
    std::uint32_t latency_cycles = 8;
    std::size_t hit_fifo_capacity = 64;
};

struct DmaLoadMetrics {
    std::uint64_t descriptors = 0;
    std::uint64_t transfer_cycles = 0;
    std::uint64_t memory_load_cycles = 0;
    std::uint64_t stall_cycles = 0;
    std::uint64_t overlap_cycles = 0;
    std::uint64_t wall_cycles = 0;
};

struct DmaSearchResult {
    DmaCompletion completion;
    DmaLoadMetrics record_load;
};

struct ModeMetrics {
    SearchMode mode = SearchMode::FullSweep;
    std::uint64_t queries = 0;
    std::uint64_t failures = 0;
    std::uint64_t matched_hits = 0;
    std::uint64_t zero_hit_queries = 0;
    std::uint64_t empty_slices = 0;
    std::uint64_t completed_batches = 0;
    std::uint64_t compute_cycles = 0;
    std::uint64_t dma_transfer_cycles = 0;
    std::uint64_t dma_stall_cycles = 0;
    std::uint64_t wall_cycles = 0;
    std::size_t fifo_high_watermark = 0;
};

struct SuiteMetrics {
    bool passed = true;
    DmaLoadMetrics record_load;
    std::vector<ModeMetrics> modes;
};

const char* mode_name(SearchMode mode);

}  // namespace phase1::dma
