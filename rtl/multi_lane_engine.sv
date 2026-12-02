module multi_lane_engine #(
    parameter int NUM_LANES = 8,
    parameter int MEM_DEPTH = 50000,
    parameter int INDEX_WIDTH = 32
) (
    input  logic                         clk,
    input  logic                         rst_n,
    input  logic                         load_en,
    input  logic [INDEX_WIDTH-1:0]       load_index,
    input  logic [511:0]                 load_data,
    input  logic                         start_search,
    input  logic [1:0]                   search_mode,
    input  logic [INDEX_WIDTH-1:0]       active_record_count,
    input  logic [INDEX_WIDTH-1:0]       category_slice_start,
    input  logic [INDEX_WIDTH-1:0]       category_slice_count,
    input  logic [INDEX_WIDTH-1:0]       batch_size,
    input  logic                         category_en,
    input  logic [15:0]                  category_query,
    input  logic [111:0]                 mpn_query,
    input  logic [111:0]                 mpn_mask,
    input  logic                         param0_en,
    input  logic [63:0]                  param0_min,
    input  logic [63:0]                  param0_max,
    input  logic                         param1_en,
    input  logic [63:0]                  param1_min,
    input  logic [63:0]                  param1_max,
    input  logic                         param2_en,
    input  logic [63:0]                  param2_min,
    input  logic [63:0]                  param2_max,
    input  logic                         sku_en,
    input  logic [31:0]                  sku_query,
    input  logic [31:0]                  sku_mask,
    input  logic [143:0]                 flags_value,
    input  logic [143:0]                 flags_mask,
    input  logic                         supplier_en,
    input  logic [15:0]                  supplier_query,
    input  logic                         dual_hit_en,
    output logic                         busy,
    output logic                         done,
    output logic [NUM_LANES-1:0]         lane_out_valid,
    output logic [NUM_LANES-1:0]         lane_out_match,
    output logic [NUM_LANES*INDEX_WIDTH-1:0] hit_indices,
    output logic [63:0]                  total_cycles,
    output logic [63:0]                  active_cycles,
    output logic [63:0]                  hit_count,
    output logic [INDEX_WIDTH-1:0]       batches_completed
);
    localparam int BANK_DEPTH =
        (MEM_DEPTH + NUM_LANES - 1) / NUM_LANES;
    localparam int BANK_ADDR_WIDTH =
        (BANK_DEPTH <= 1) ? 1 : $clog2(BANK_DEPTH);
    localparam logic [INDEX_WIDTH-1:0] LANE_COUNT = NUM_LANES;

    logic [NUM_LANES-1:0] bank_wr_en;
    logic [NUM_LANES-1:0] bank_rd_en;
    logic [NUM_LANES-1:0] bank_rd_valid;
    logic [BANK_ADDR_WIDTH-1:0] bank_wr_addr [0:NUM_LANES-1];
    logic [BANK_ADDR_WIDTH-1:0] bank_rd_addr [0:NUM_LANES-1];
    logic [511:0] bank_rd_data [0:NUM_LANES-1];
    logic [INDEX_WIDTH-1:0] lane_record_index [0:NUM_LANES-1];
    logic [INDEX_WIDTH-1:0] index_at_bank [0:NUM_LANES-1];
    logic [INDEX_WIDTH-1:0] index_after_bank [0:NUM_LANES-1];
    logic [INDEX_WIDTH-1:0] index_after_compare [0:NUM_LANES-1];
    logic [INDEX_WIDTH-1:0] scan_base;
    logic [INDEX_WIDTH-1:0] scan_start;
    logic [INDEX_WIDTH-1:0] scan_end;
    logic [INDEX_WIDTH-1:0] group_record_count;
    logic scan_active;
    logic scan_done;
    logic dispatcher_start;
    logic [1:0] drain_cycles;
    logic [63:0] hit_increment;

    always_comb begin
        group_record_count = '0;
        for (int lane = 0; lane < NUM_LANES; lane++) begin
            lane_record_index[lane] = scan_base + lane;
            bank_wr_en[lane] =
                load_en && (load_index < MEM_DEPTH) &&
                ((load_index % NUM_LANES) == lane);
            bank_wr_addr[lane] =
                BANK_ADDR_WIDTH'(load_index / LANE_COUNT);
            bank_rd_en[lane] =
                scan_active &&
                (lane_record_index[lane] >= scan_start) &&
                (lane_record_index[lane] < scan_end) &&
                (lane_record_index[lane] < MEM_DEPTH);
            bank_rd_addr[lane] =
                BANK_ADDR_WIDTH'(lane_record_index[lane] / LANE_COUNT);
            if (bank_rd_en[lane]) begin
                group_record_count = group_record_count + 1'b1;
            end
        end

        hit_increment = '0;
        for (int lane = 0; lane < NUM_LANES; lane++) begin
            if (lane_out_match[lane]) begin
                hit_increment = hit_increment + 1'b1;
            end
        end
    end

    assign dispatcher_start = start_search && !busy;

    search_dispatcher #(
        .NUM_LANES(NUM_LANES),
        .INDEX_WIDTH(INDEX_WIDTH)
    ) dispatcher (
        .clk(clk),
        .rst_n(rst_n),
        .start(dispatcher_start),
        .search_mode(search_mode),
        .active_record_count(active_record_count),
        .category_slice_start(category_slice_start),
        .category_slice_count(category_slice_count),
        .batch_size(batch_size),
        .group_record_count(group_record_count),
        .scan_active(scan_active),
        .scan_base(scan_base),
        .scan_start(scan_start),
        .scan_end(scan_end),
        .scan_done(scan_done),
        .batches_completed(batches_completed)
    );

    for (genvar lane = 0; lane < NUM_LANES; lane++) begin : gen_lanes
        record_bank #(
            .DEPTH(BANK_DEPTH),
            .ADDR_WIDTH(BANK_ADDR_WIDTH)
        ) bank (
            .clk(clk),
            .rst_n(rst_n),
            .wr_en(bank_wr_en[lane]),
            .wr_addr(bank_wr_addr[lane]),
            .wr_data(load_data),
            .rd_en(bank_rd_en[lane]),
            .rd_addr(bank_rd_addr[lane]),
            .rd_valid(bank_rd_valid[lane]),
            .rd_data(bank_rd_data[lane])
        );

        // The bank's registered output precedes the comparator's two stages.
        record_comparator comparator (
            .clk(clk),
            .rst_n(rst_n),
            .in_valid(bank_rd_valid[lane]),
            .record_data(bank_rd_data[lane]),
            .category_en(category_en),
            .category_query(category_query),
            .mpn_query(mpn_query),
            .mpn_mask(mpn_mask),
            .param0_en(param0_en),
            .param0_min(param0_min),
            .param0_max(param0_max),
            .param1_en(param1_en),
            .param1_min(param1_min),
            .param1_max(param1_max),
            .param2_en(param2_en),
            .param2_min(param2_min),
            .param2_max(param2_max),
            .sku_en(sku_en),
            .sku_query(sku_query),
            .sku_mask(sku_mask),
            .flags_value(flags_value),
            .flags_mask(flags_mask),
            .supplier_en(supplier_en),
            .supplier_query(supplier_query),
            .dual_hit_en(dual_hit_en),
            .out_valid(lane_out_valid[lane]),
            .out_match(lane_out_match[lane])
        );

        assign hit_indices[lane*INDEX_WIDTH +: INDEX_WIDTH] =
            index_after_compare[lane];
    end

    always_ff @(posedge clk) begin
        if (!rst_n) begin
            for (int lane = 0; lane < NUM_LANES; lane++) begin
                index_at_bank[lane] <= '0;
                index_after_bank[lane] <= '0;
                index_after_compare[lane] <= '0;
            end
        end else begin
            for (int lane = 0; lane < NUM_LANES; lane++) begin
                if (bank_rd_en[lane]) begin
                    index_at_bank[lane] <= lane_record_index[lane];
                end
                if (bank_rd_valid[lane]) begin
                    index_after_bank[lane] <= index_at_bank[lane];
                end
                index_after_compare[lane] <= index_after_bank[lane];
            end
        end
    end

    always_ff @(posedge clk) begin
        if (!rst_n) begin
            busy <= 1'b0;
            done <= 1'b0;
            drain_cycles <= '0;
            total_cycles <= '0;
            active_cycles <= '0;
            hit_count <= '0;
        end else begin
            done <= 1'b0;

            if (dispatcher_start) begin
                busy <= 1'b1;
                drain_cycles <= '0;
                total_cycles <= '0;
                active_cycles <= '0;
                hit_count <= '0;
            end else begin
                if (busy) begin
                    total_cycles <= total_cycles + 1'b1;
                end
                if (scan_active) begin
                    active_cycles <= active_cycles + 1'b1;
                end
                hit_count <= hit_count + hit_increment;

                if (scan_done) begin
                    drain_cycles <= 2;
                end else if (drain_cycles != 0) begin
                    drain_cycles <= drain_cycles - 1'b1;
                    if (drain_cycles == 1) begin
                        busy <= 1'b0;
                        done <= 1'b1;
                    end
                end
            end
        end
    end
endmodule
