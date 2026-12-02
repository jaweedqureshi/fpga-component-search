#pragma once

#include "Vmulti_lane_engine.h"
#include "dma_contract.h"
#include "record_codec.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace phase1::dma {

class HostDmaSimulator {
public:
    HostDmaSimulator(Vmulti_lane_engine& dut, std::size_t lane_count,
                     DmaConfig config);

    SuiteMetrics run(const std::vector<phase1::Record>& records,
                     const std::vector<phase1::Query>& queries);
    DmaSearchResult search(const std::vector<phase1::Record>& records,
                           const QueryParameters& parameters);
    std::vector<DmaSearchResult> search_batch(
        const std::vector<phase1::Record>& records,
        const std::vector<QueryParameters>& parameters);

    static bool validate_descriptor(const DmaDescriptor& descriptor,
                                    std::uint64_t host_memory_bytes,
                                    std::string& error);

private:
    struct StoredRecord {
        phase1::Record record;
        std::uint32_t global_index = 0;
        std::uint32_t batch_index = 0;
        phase1::PackedRecord packed{};
    };

    struct StagingSlot {
        DmaDescriptor descriptor;
        std::vector<phase1::PackedRecord> records;
        std::uint64_t cycles_remaining = 0;
        bool ready = false;
    };

    void reset_engine();
    void tick();
    void idle_dma_cycles(std::uint64_t cycles, DmaCompletion* completion,
                         bool dispatch_blocked);
    DmaLoadMetrics load_records(const std::vector<StoredRecord>& records);
    DmaCompletion execute_query(
        const QueryParameters& parameters,
        const std::vector<StoredRecord>& stored_records,
        const std::vector<phase1::Record>& original_records);

    Vmulti_lane_engine& dut_;
    std::size_t lane_count_;
    DmaConfig config_;
    std::deque<HitIndexEntry> hit_fifo_;
};

}  // namespace phase1::dma
