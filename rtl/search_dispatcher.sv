module search_dispatcher #(
    parameter int NUM_LANES = 8,
    parameter int INDEX_WIDTH = 32
) (
    input  logic                     clk,
    input  logic                     rst_n,
    input  logic                     start,
    input  logic [1:0]               search_mode,
    input  logic [INDEX_WIDTH-1:0]   active_record_count,
    input  logic [INDEX_WIDTH-1:0]   category_slice_start,
    input  logic [INDEX_WIDTH-1:0]   category_slice_count,
    input  logic [INDEX_WIDTH-1:0]   batch_size,
    input  logic [INDEX_WIDTH-1:0]   group_record_count,
    output logic                     scan_active,
    output logic [INDEX_WIDTH-1:0]   scan_base,
    output logic [INDEX_WIDTH-1:0]   scan_start,
    output logic [INDEX_WIDTH-1:0]   scan_end,
    output logic                     scan_done,
    output logic [INDEX_WIDTH-1:0]   batches_completed
);
    localparam logic [INDEX_WIDTH-1:0] LANE_COUNT = NUM_LANES;
    localparam logic [INDEX_WIDTH:0] LANE_COUNT_EXT = {1'b0, LANE_COUNT};

    logic [INDEX_WIDTH:0] groups_remaining;
    logic [INDEX_WIDTH:0] slot_count;
    logic [INDEX_WIDTH:0] group_count;
    logic [INDEX_WIDTH-1:0] start_offset;
    logic [INDEX_WIDTH-1:0] requested_start;
    logic [INDEX_WIDTH-1:0] requested_count;
    logic [INDEX_WIDTH-1:0] normalized_batch_size;
    logic [INDEX_WIDTH-1:0] batch_size_latched;
    logic [INDEX_WIDTH-1:0] records_to_batch_end;
    logic [1:0] mode_latched;

    always_comb begin
        if (search_mode == 2'b10) begin
            if (category_slice_start >= active_record_count) begin
                requested_start = active_record_count;
                requested_count = '0;
            end else begin
                requested_start = category_slice_start;
                requested_count =
                    (category_slice_count >
                     active_record_count - category_slice_start)
                        ? active_record_count - category_slice_start
                        : category_slice_count;
            end
        end else begin
            requested_start = '0;
            requested_count = active_record_count;
        end

        start_offset = requested_start % LANE_COUNT;
        slot_count = {1'b0, start_offset} + {1'b0, requested_count};
        if (requested_count == 0) begin
            group_count = '0;
        end else begin
            group_count =
                (slot_count + LANE_COUNT_EXT - 1'b1) / LANE_COUNT_EXT;
        end
        normalized_batch_size =
            (batch_size < LANE_COUNT) ? LANE_COUNT : batch_size;
    end

    assign scan_active = groups_remaining != 0;

    always_ff @(posedge clk) begin
        if (!rst_n) begin
            groups_remaining <= '0;
            scan_base <= '0;
            scan_start <= '0;
            scan_end <= '0;
            scan_done <= 1'b0;
            batches_completed <= '0;
            batch_size_latched <= LANE_COUNT;
            records_to_batch_end <= LANE_COUNT;
            mode_latched <= 2'b00;
        end else begin
            scan_done <= 1'b0;

            if (start && !scan_active) begin
                scan_start <= requested_start;
                scan_end <= requested_start + requested_count;
                scan_base <=
                    (requested_start / NUM_LANES) * NUM_LANES;
                groups_remaining <= group_count;
                batches_completed <= '0;
                batch_size_latched <= normalized_batch_size;
                records_to_batch_end <= normalized_batch_size;
                mode_latched <= search_mode;
                if (requested_count == 0) begin
                    scan_done <= 1'b1;
                end
            end else if (scan_active) begin
                if (mode_latched == 2'b01) begin
                    if (group_record_count >= records_to_batch_end) begin
                        batches_completed <= batches_completed + 1'b1;
                        records_to_batch_end <=
                            batch_size_latched -
                            (group_record_count - records_to_batch_end);
                    end else begin
                        records_to_batch_end <=
                            records_to_batch_end - group_record_count;
                        if (groups_remaining == 1) begin
                            batches_completed <= batches_completed + 1'b1;
                        end
                    end
                end

                if (groups_remaining == 1) begin
                    groups_remaining <= '0;
                    scan_done <= 1'b1;
                end else begin
                    groups_remaining <= groups_remaining - 1'b1;
                    scan_base <= scan_base + LANE_COUNT;
                end
            end
        end
    end
endmodule
