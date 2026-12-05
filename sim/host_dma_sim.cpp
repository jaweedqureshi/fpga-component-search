#include "host_dma_sim.hpp"

#include "golden_model.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace phase1::dma {
namespace {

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

template <typename Records>
std::pair<std::uint32_t, std::uint32_t> category_slice(
    const Records& records, const phase1::Query& query) {
    if (!query.category_en) {
        return {0, static_cast<std::uint32_t>(records.size())};
    }
    const auto first = std::lower_bound(
        records.begin(), records.end(), query.category_query,
        [](const auto& record, std::uint16_t category) {
            return record.record.category_id < category;
        });
    const auto last = std::upper_bound(
        first, records.end(), query.category_query,
        [](std::uint16_t category, const auto& record) {
            return category < record.record.category_id;
        });
    return {static_cast<std::uint32_t>(first - records.begin()),
            static_cast<std::uint32_t>(last - first)};
}

std::uint64_t scan_groups(std::uint32_t start, std::uint32_t count,
                          std::size_t lanes) {
    if (count == 0) {
        return 0;
    }
    return (start % lanes + count + lanes - 1) / lanes;
}

const char* status_name(CompletionStatus status) {
    switch (status) {
        case CompletionStatus::Complete:
            return "complete";
        case CompletionStatus::EmptySlice:
            return "empty-slice";
        case CompletionStatus::InvalidDescriptor:
            return "invalid-descriptor";
        case CompletionStatus::HitFifoTooSmall:
            return "hit-fifo-too-small";
        case CompletionStatus::HitFifoOverflow:
            return "hit-fifo-overflow";
        case CompletionStatus::EngineTimeout:
            return "engine-timeout";
        case CompletionStatus::HitSetMismatch:
            return "hit-set-mismatch";
    }
    return "unknown";
}

}  // namespace

const char* mode_name(SearchMode mode) {
    switch (mode) {
        case SearchMode::FullSweep:
            return "A";
        case SearchMode::MicroBatch:
            return "B";
        case SearchMode::CategorySlice:
            return "C";
    }
    return "?";
}

bool HostDmaSimulator::validate_descriptor(
    const DmaDescriptor& descriptor, std::uint64_t host_memory_bytes,
    std::string& error) {
    if (descriptor.host_offset_bytes % kRecordBytes != 0) {
        error = "host_offset_bytes is not 64-byte aligned";
        return false;
    }
    if (descriptor.host_offset_bytes > host_memory_bytes) {
        error = "host_offset_bytes is outside the host buffer";
        return false;
    }
    if (descriptor.record_count == 0) {
        if ((descriptor.flags & DmaEmptySlice) == 0) {
            error = "zero-length descriptor lacks DmaEmptySlice";
            return false;
        }
        return true;
    }
    if ((descriptor.flags & DmaEmptySlice) != 0) {
        error = "DmaEmptySlice descriptor must have zero records";
        return false;
    }
    const auto available_records =
        (host_memory_bytes - descriptor.host_offset_bytes) / kRecordBytes;
    if (descriptor.record_count > available_records) {
        error = "descriptor extends beyond the host buffer";
        return false;
    }
    return true;
}

HostDmaSimulator::HostDmaSimulator(Vmulti_lane_engine& dut,
                                   std::size_t lane_count,
                                   DmaConfig config)
    : dut_(dut), lane_count_(lane_count), config_(config) {
    if ((lane_count_ != 8 && lane_count_ != 16) ||
        config_.batch_size == 0 ||
        config_.batch_size > kEngineMemoryDepth ||
        config_.hit_fifo_capacity < lane_count_) {
        throw std::invalid_argument(
            "DMA config requires 8/16 lanes, batch_size in [1,100000], "
            "and hit_fifo_capacity >= lane count");
    }
    reset_engine();
}

void HostDmaSimulator::reset_engine() {
    dut_.clk = 0;
    dut_.rst_n = 0;
    dut_.load_en = 0;
    dut_.load_index = 0;
    dut_.start_search = 0;
    dut_.search_mode = 0;
    dut_.active_record_count = 0;
    dut_.category_slice_start = 0;
    dut_.category_slice_count = 0;
    dut_.batch_size = config_.batch_size;
    tick();
    tick();
    dut_.rst_n = 1;
}

void HostDmaSimulator::tick() {
    dut_.clk = 0;
    dut_.eval();
    dut_.clk = 1;
    dut_.eval();
    dut_.clk = 0;
    dut_.eval();
}

void HostDmaSimulator::idle_dma_cycles(std::uint64_t cycles,
                                       DmaCompletion* completion,
                                       bool dispatch_blocked) {
    dut_.load_en = 0;
    dut_.start_search = 0;
    for (std::uint64_t cycle = 0; cycle < cycles; ++cycle) {
        tick();
        if (completion != nullptr) {
            ++completion->wall_cycles;
            ++completion->dma_transfer_cycles;
            if (dispatch_blocked) {
                ++completion->dma_stall_cycles;
            }
        }
    }
}

DmaLoadMetrics HostDmaSimulator::load_records(
    const std::vector<StoredRecord>& records) {
    DmaLoadMetrics metrics;
    if (records.empty()) {
        return metrics;
    }

    std::vector<phase1::PackedRecord> host_memory;
    host_memory.reserve(records.size());
    for (const auto& record : records) {
        host_memory.push_back(record.packed);
    }
    const auto host_memory_bytes =
        static_cast<std::uint64_t>(host_memory.size()) * kRecordBytes;
    std::vector<DmaDescriptor> descriptors;
    for (std::size_t start = 0; start < records.size();
         start += config_.batch_size) {
        const auto count = static_cast<std::uint32_t>(
            std::min<std::size_t>(config_.batch_size, records.size() - start));
        std::uint32_t flags = DmaCategorySorted;
        if (start == 0) {
            flags |= DmaFirst;
        }
        if (start + count == records.size()) {
            flags |= DmaLast;
        }
        descriptors.push_back(
            {static_cast<std::uint64_t>(start) * kRecordBytes, count, flags});
    }

    std::array<StagingSlot, 2> slots;
    const auto begin_transfer = [&](std::size_t slot_index,
                                   const DmaDescriptor& descriptor) {
        std::string error;
        if (!validate_descriptor(descriptor, host_memory_bytes, error)) {
            throw std::runtime_error("invalid DMA descriptor: " + error);
        }
        auto& slot = slots[slot_index];
        if (!slot.records.empty() && !slot.ready) {
            throw std::logic_error("attempted to reuse a busy DMA staging slot");
        }
        slot.descriptor = descriptor;
        slot.cycles_remaining =
            static_cast<std::uint64_t>(config_.latency_cycles) +
            descriptor.record_count;
        slot.ready = false;
        slot.records.clear();
    };
    const auto advance_transfer = [&](std::size_t slot_index, bool loading,
                                      bool waiting_for_slot) {
        auto& slot = slots[slot_index];
        if (slot.ready || slot.cycles_remaining == 0) {
            return;
        }
        ++metrics.transfer_cycles;
        if (loading) {
            ++metrics.overlap_cycles;
        }
        if (waiting_for_slot) {
            ++metrics.stall_cycles;
        }
        --slot.cycles_remaining;
        if (slot.cycles_remaining == 0) {
            const auto first_record = static_cast<std::size_t>(
                slot.descriptor.host_offset_bytes / kRecordBytes);
            const auto last_record =
                first_record + slot.descriptor.record_count;
            slot.records.assign(host_memory.begin() + first_record,
                                host_memory.begin() + last_record);
            slot.ready = true;
            ++metrics.descriptors;
        }
    };

    begin_transfer(0, descriptors.front());
    while (!slots[0].ready) {
        tick();
        ++metrics.wall_cycles;
        advance_transfer(0, false, false);
    }

    for (std::size_t descriptor_index = 0;
         descriptor_index < descriptors.size(); ++descriptor_index) {
        const auto current_slot = descriptor_index % slots.size();
        const auto next_slot = (descriptor_index + 1) % slots.size();
        auto& slot = slots[current_slot];
        if (!slot.ready ||
            slot.records.size() != slot.descriptor.record_count) {
            throw std::logic_error("DMA staging descriptor is not ready");
        }

        const bool has_next = descriptor_index + 1 < descriptors.size();
        if (has_next) {
            begin_transfer(next_slot, descriptors[descriptor_index + 1]);
        }
        const auto first_record = static_cast<std::size_t>(
            slot.descriptor.host_offset_bytes / kRecordBytes);
        for (std::size_t i = 0; i < slot.records.size(); ++i) {
            dut_.load_index = static_cast<std::uint32_t>(first_record + i);
            pack_wide(slot.records[i].data(), slot.records[i].size(),
                      dut_.load_data);
            dut_.load_en = 1;
            tick();
            ++metrics.wall_cycles;
            ++metrics.memory_load_cycles;
            if (has_next) {
                advance_transfer(next_slot, true, false);
            }
        }
        dut_.load_en = 0;

        if (has_next) {
            while (!slots[next_slot].ready) {
                tick();
                ++metrics.wall_cycles;
                advance_transfer(next_slot, false, true);
            }
        }
        slot.ready = false;
        slot.records.clear();
    }
    dut_.load_en = 0;
    return metrics;
}

DmaCompletion HostDmaSimulator::execute_query(
    const QueryParameters& parameters,
    const std::vector<StoredRecord>& stored_records,
    const std::vector<phase1::Record>& original_records) {
    DmaCompletion completion;
    completion.query_id = parameters.criteria.query_id;
    const auto& query = parameters.criteria;
    auto [scan_start, scan_count] =
        parameters.mode == SearchMode::CategorySlice
            ? category_slice(stored_records, query)
            : std::pair<std::uint32_t, std::uint32_t>{
                  0, static_cast<std::uint32_t>(stored_records.size())};
    completion.status =
        scan_count == 0 ? CompletionStatus::EmptySlice
                        : CompletionStatus::Complete;

    phase1::Query hardware_query = query;
    hardware_query.micro_batch.clear();
    idle_dma_cycles(config_.latency_cycles, &completion, true);

    dut_.search_mode = static_cast<std::uint8_t>(parameters.mode);
    dut_.active_record_count =
        static_cast<std::uint32_t>(stored_records.size());
    dut_.category_slice_start = scan_start;
    dut_.category_slice_count = scan_count;
    dut_.batch_size = parameters.batch_size;
    drive_query(dut_, hardware_query);

    const auto expected = [&] {
        std::vector<std::uint32_t> indices;
        for (std::size_t local = scan_start;
             local < static_cast<std::size_t>(scan_start) + scan_count;
             ++local) {
            const auto global = stored_records[local].global_index;
            if (phase1::golden_match(original_records[global], hardware_query)) {
                indices.push_back(global);
            }
        }
        std::sort(indices.begin(), indices.end());
        return indices;
    }();

    const auto groups = scan_groups(scan_start, scan_count, lane_count_);
    const auto aligned_start =
        (scan_start / lane_count_) * static_cast<std::uint32_t>(lane_count_);
    const auto cycle_limit = groups + 8;
    std::vector<HitIndexEntry> captured_hits;
    std::string error;

    dut_.start_search = 1;
    tick();
    ++completion.wall_cycles;
    dut_.start_search = 0;

    std::uint64_t search_cycles = 0;
    bool done = false;
    for (std::uint64_t cycle = 0; cycle < cycle_limit; ++cycle) {
        tick();
        ++search_cycles;
        ++completion.wall_cycles;

        const auto valid_mask =
            static_cast<std::uint32_t>(dut_.lane_out_valid);
        const auto match_mask =
            static_cast<std::uint32_t>(dut_.lane_out_match);
        std::uint32_t expected_valid_mask = 0;
        if (cycle >= 2 && cycle - 2 < groups) {
            const auto base =
                aligned_start + static_cast<std::uint32_t>(cycle - 2) *
                                    static_cast<std::uint32_t>(lane_count_);
            for (std::size_t lane = 0; lane < lane_count_; ++lane) {
                const auto local = base + static_cast<std::uint32_t>(lane);
                if (local >= scan_start &&
                    local < scan_start + scan_count) {
                    expected_valid_mask |= 1U << lane;
                }
            }
        }
        if (valid_mask != expected_valid_mask && error.empty()) {
            error = "lane out_valid mask is misaligned";
        }

        for (std::size_t lane = 0; lane < lane_count_; ++lane) {
            const bool valid = ((valid_mask >> lane) & 1U) != 0;
            const bool match = ((match_mask >> lane) & 1U) != 0;
            if (match && !valid && error.empty()) {
                error = "lane reported a match without out_valid";
            }
            if (!valid || !match) {
                continue;
            }
            const auto local = dut_.hit_indices[lane];
            if (local >= stored_records.size()) {
                if (error.empty()) {
                    error = "hit index is outside the loaded record range";
                }
                continue;
            }
            if ((local % lane_count_) != lane && error.empty()) {
                error = "hit index was returned by the wrong lane";
            }
            const auto& stored = stored_records[local];
            if (hit_fifo_.size() >= config_.hit_fifo_capacity) {
                if (error.empty()) {
                    error = "hit FIFO overflow";
                }
                continue;
            }
            hit_fifo_.push_back(
                {stored.global_index, static_cast<std::uint16_t>(lane),
                 stored.batch_index});
            completion.fifo_high_watermark =
                std::max(completion.fifo_high_watermark, hit_fifo_.size());
        }
        while (!hit_fifo_.empty()) {
            captured_hits.push_back(hit_fifo_.front());
            hit_fifo_.pop_front();
        }

        if (dut_.done) {
            done = true;
            break;
        }
    }
    if (!done && error.empty()) {
        error = "engine did not complete before timeout";
    }

    completion.compute_cycles = search_cycles + 1;
    completion.active_cycles = dut_.active_cycles;
    const auto reported_compute_cycles =
        static_cast<std::uint64_t>(dut_.total_cycles) + 1;
    if (reported_compute_cycles != completion.compute_cycles && error.empty()) {
        error = "engine cycle counter disagrees with simulated cycles";
    }
    if (dut_.hit_count != captured_hits.size() && error.empty()) {
        error = "engine hit counter disagrees with captured hit entries";
    }
    const auto effective_batch_size = std::max<std::uint32_t>(
        parameters.batch_size, static_cast<std::uint32_t>(lane_count_));
    const auto expected_batches =
        parameters.mode == SearchMode::MicroBatch && scan_count != 0
            ? (scan_count + effective_batch_size - 1) / effective_batch_size
            : 0;
    if (dut_.batches_completed != expected_batches && error.empty()) {
        error = "engine batch counter disagrees with dispatched work";
    }

    std::vector<std::uint32_t> actual;
    actual.reserve(captured_hits.size());
    for (const auto& hit : captured_hits) {
        actual.push_back(hit.global_record_index);
    }
    std::sort(actual.begin(), actual.end());
    if (actual != expected && error.empty()) {
        error = "hit index set differs from the C++ golden model";
    }
    if (error.empty() && scan_count != 0 &&
        dut_.active_cycles != groups) {
        error = "engine active cycle counter disagrees with scan size";
    }
    const auto expected_total_cycles =
        scan_count == 0 ? 1 : dut_.active_cycles + 4;
    if (error.empty() && dut_.total_cycles != expected_total_cycles) {
        error = "engine total cycle counter disagrees with its pipeline drain";
    }
    if (!error.empty()) {
        completion.error = error;
        if (error == "hit FIFO overflow") {
            completion.status = CompletionStatus::HitFifoOverflow;
        } else if (error == "engine did not complete before timeout") {
            completion.status = CompletionStatus::EngineTimeout;
        } else {
            completion.status = CompletionStatus::HitSetMismatch;
        }
    }
    completion.batches_completed = dut_.batches_completed;

    const auto packet_count = std::max<std::size_t>(
        1, (captured_hits.size() + config_.hit_fifo_capacity - 1) /
               config_.hit_fifo_capacity);
    std::size_t next_hit = 0;
    for (std::size_t packet = 0; packet < packet_count; ++packet) {
        const auto count = std::min<std::size_t>(
            config_.hit_fifo_capacity, captured_hits.size() - next_hit);
        for (std::size_t i = 0; i < count; ++i) {
            hit_fifo_.push_back(captured_hits[next_hit + i]);
        }
        completion.fifo_high_watermark =
            std::max(completion.fifo_high_watermark, hit_fifo_.size());
        idle_dma_cycles(config_.latency_cycles, &completion, true);

        const auto data_cycles =
            (hit_fifo_.size() + lane_count_ - 1) / lane_count_;
        for (std::size_t cycle = 0; cycle < data_cycles; ++cycle) {
            const auto to_drain =
                std::min<std::size_t>(lane_count_, hit_fifo_.size());
            for (std::size_t i = 0; i < to_drain; ++i) {
                completion.hits.push_back(hit_fifo_.front());
                hit_fifo_.pop_front();
            }
            idle_dma_cycles(1, &completion, true);
        }
        next_hit += count;
    }
    if (completion.hits.size() != captured_hits.size() &&
        completion.error.empty()) {
        completion.error = "completion DMA did not return every hit entry";
        completion.status = CompletionStatus::HitSetMismatch;
    }
    return completion;
}

DmaSearchResult HostDmaSimulator::search(
    const std::vector<phase1::Record>& records,
    const QueryParameters& parameters) {
    auto results = search_batch(records, {parameters});
    return std::move(results.front());
}

std::vector<DmaSearchResult> HostDmaSimulator::search_batch(
    const std::vector<phase1::Record>& records,
    const std::vector<QueryParameters>& parameters) {
    if (records.empty() || records.size() > kEngineMemoryDepth) {
        throw std::invalid_argument(
            "DMA simulator requires 1 to 100000 records");
    }
    if (parameters.empty()) {
        throw std::invalid_argument("DMA search batch must contain a query");
    }
    for (const auto& query : parameters) {
        if (query.batch_size == 0 ||
            query.batch_size > kEngineMemoryDepth) {
            throw std::invalid_argument(
                "search batch_size must be between 1 and 100000");
        }
    }

    std::vector<std::uint32_t> order(records.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(),
                     [&records](std::uint32_t left, std::uint32_t right) {
                         return records[left].category_id <
                                records[right].category_id;
                     });

    std::vector<StoredRecord> stored_records;
    stored_records.reserve(records.size());
    for (std::size_t local = 0; local < order.size(); ++local) {
        const auto global = order[local];
        stored_records.push_back(
            {records[global], global,
             static_cast<std::uint32_t>(local / config_.batch_size),
             phase1::pack_record(records[global])});
    }

    const auto record_load = load_records(stored_records);
    std::vector<DmaSearchResult> results;
    results.reserve(parameters.size());
    for (const auto& query : parameters) {
        DmaSearchResult result;
        result.record_load = record_load;
        result.completion =
            execute_query(query, stored_records, records);
        results.push_back(std::move(result));
    }
    return results;
}

SuiteMetrics HostDmaSimulator::run(
    const std::vector<phase1::Record>& records,
    const std::vector<phase1::Query>& queries) {
    if (records.empty() || records.size() > kEngineMemoryDepth) {
        throw std::invalid_argument(
            "DMA simulator requires 1 to 100000 records");
    }
    if (queries.empty()) {
        throw std::invalid_argument("DMA simulator requires at least one query");
    }

    std::vector<std::uint32_t> order(records.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(),
                     [&records](std::uint32_t left, std::uint32_t right) {
                         return records[left].category_id <
                                records[right].category_id;
                     });

    std::vector<StoredRecord> stored_records;
    stored_records.reserve(records.size());
    for (std::size_t local = 0; local < order.size(); ++local) {
        const auto global = order[local];
        stored_records.push_back(
            {records[global], global,
             static_cast<std::uint32_t>(local / config_.batch_size),
             phase1::pack_record(records[global])});
    }

    SuiteMetrics suite;
    suite.record_load = load_records(stored_records);
    std::vector<phase1::Query> test_queries = queries;
    std::array<bool, 65536> category_present{};
    for (const auto& record : records) {
        category_present[record.category_id] = true;
    }
    const auto missing_category =
        std::find(category_present.begin(), category_present.end(), false);
    if (missing_category == category_present.end()) {
        throw std::logic_error("empty-slice test requires a missing category");
    }
    phase1::Query empty_slice_query;
    empty_slice_query.query_id = "DMA-EMPTY-SLICE";
    empty_slice_query.description = "DMA host dispatcher empty category slice";
    empty_slice_query.category_en = true;
    empty_slice_query.category_query = static_cast<std::uint16_t>(
        missing_category - category_present.begin());
    empty_slice_query.sku_en = false;
    empty_slice_query.supplier_en = false;
    empty_slice_query.param_en.fill(false);
    empty_slice_query.mpn_mask.fill(0);
    empty_slice_query.flags_mask.fill(0);
    empty_slice_query.expect_found = false;
    test_queries.push_back(std::move(empty_slice_query));

    const std::array<SearchMode, 3> modes{
        SearchMode::FullSweep, SearchMode::MicroBatch,
        SearchMode::CategorySlice};
    for (const auto mode : modes) {
        ModeMetrics mode_metrics;
        mode_metrics.mode = mode;
        for (const auto& query : test_queries) {
            QueryParameters parameters{query, mode, config_.batch_size};
            auto completion =
                execute_query(parameters, stored_records, records);
            ++mode_metrics.queries;
            mode_metrics.compute_cycles += completion.compute_cycles;
            mode_metrics.dma_transfer_cycles +=
                completion.dma_transfer_cycles;
            mode_metrics.dma_stall_cycles += completion.dma_stall_cycles;
            mode_metrics.wall_cycles += completion.wall_cycles;
            mode_metrics.matched_hits += completion.hits.size();
            mode_metrics.fifo_high_watermark =
                std::max(mode_metrics.fifo_high_watermark,
                         completion.fifo_high_watermark);
            if (completion.hits.empty()) {
                ++mode_metrics.zero_hit_queries;
            }
            if (completion.status == CompletionStatus::EmptySlice) {
                ++mode_metrics.empty_slices;
            }
            if ((completion.status != CompletionStatus::Complete &&
                 completion.status != CompletionStatus::EmptySlice) ||
                !completion.error.empty()) {
                ++mode_metrics.failures;
                suite.passed = false;
                std::cerr << "[FAIL] DMA lanes=" << lane_count_
                          << " mode=" << mode_name(mode)
                          << " query=" << query.query_id
                          << " status=" << status_name(completion.status)
                          << " expected/actual hit sets differ";
                if (!completion.error.empty()) {
                    std::cerr << " error=" << completion.error;
                }
                std::cerr << '\n';
            }
            mode_metrics.completed_batches +=
                completion.batches_completed;
        }

        std::cout << (mode_metrics.failures == 0 ? "[PASS] " : "[FAIL] ")
                  << "DMA lanes=" << lane_count_
                  << " mode=" << mode_name(mode)
                  << " queries=" << mode_metrics.queries
                  << " hits=" << mode_metrics.matched_hits
                  << " zero_hit_queries=" << mode_metrics.zero_hit_queries
                  << " empty_slices=" << mode_metrics.empty_slices
                  << " completed_batches=" << mode_metrics.completed_batches
                  << " compute_cycles=" << mode_metrics.compute_cycles
                  << " dma_transfer_cycles="
                  << mode_metrics.dma_transfer_cycles
                  << " dma_stall_cycles=" << mode_metrics.dma_stall_cycles
                  << " wall_cycles=" << mode_metrics.wall_cycles
                  << " hit_fifo_high_watermark="
                  << mode_metrics.fifo_high_watermark
                  << " hit_set_mismatches=" << mode_metrics.failures << '\n';
        suite.modes.push_back(mode_metrics);
    }

    std::cout << (suite.passed ? "[PASS] " : "[FAIL] ")
              << "DMA record_load records=" << records.size()
              << " descriptors=" << suite.record_load.descriptors
              << " transfer_cycles=" << suite.record_load.transfer_cycles
              << " memory_load_cycles=" << suite.record_load.memory_load_cycles
              << " stall_cycles=" << suite.record_load.stall_cycles
              << " overlap_cycles=" << suite.record_load.overlap_cycles
              << " wall_cycles=" << suite.record_load.wall_cycles << '\n';
    return suite;
}

}  // namespace phase1::dma
