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
    localparam bit LANES_ARE_POWER_OF_TWO =
        (NUM_LANES > 0) && ((NUM_LANES & (NUM_LANES - 1)) == 0);
    localparam int LANE_SHIFT = (NUM_LANES > 1) ? $clog2(NUM_LANES) : 0;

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

    // Constant branches become masks/shifts for power-of-two lane counts;
    // other counts use constant modulo/division.
    function automatic logic [INDEX_WIDTH-1:0] lane_remainder(
        input logic [INDEX_WIDTH-1:0] value
    );
        if (LANES_ARE_POWER_OF_TWO) begin
            lane_remainder = value & INDEX_WIDTH'(NUM_LANES - 1);
        end else begin
            lane_remainder = value % INDEX_WIDTH'(NUM_LANES);
        end
    endfunction

    function automatic logic [INDEX_WIDTH-1:0] aligned_lane_base(
        input logic [INDEX_WIDTH-1:0] value
    );
        if (LANES_ARE_POWER_OF_TWO) begin
            aligned_lane_base = (value >> LANE_SHIFT) << LANE_SHIFT;
        end else begin
            aligned_lane_base =
                (value / INDEX_WIDTH'(NUM_LANES)) *
                INDEX_WIDTH'(NUM_LANES);
        end
    endfunction

    function automatic logic [INDEX_WIDTH:0] groups_for_slots(
        input logic [INDEX_WIDTH:0] slots
    );
        logic [INDEX_WIDTH:0] rounded_slots;
        begin
            rounded_slots = slots + LANE_COUNT_EXT - 1'b1;
            if (LANES_ARE_POWER_OF_TWO) begin
                groups_for_slots = rounded_slots >> LANE_SHIFT;
            end else begin
                groups_for_slots = rounded_slots / LANE_COUNT_EXT;
            end
        end
    endfunction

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

        start_offset = lane_remainder(requested_start);
        slot_count = {1'b0, start_offset} + {1'b0, requested_count};
        if (requested_count == 0) begin
            group_count = '0;
        end else begin
            group_count = groups_for_slots(slot_count);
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
                scan_base <= aligned_lane_base(requested_start);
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
                        if ((groups_remaining == 1) &&
                            (group_record_count > records_to_batch_end)) begin
                            // Count both the final full batch and its nonempty
                            // trailing partial batch.
                            batches_completed <=
                                batches_completed + INDEX_WIDTH'(2);
                        end else begin
                            batches_completed <= batches_completed + 1'b1;
                        end
                        records_to_batch_end <=
                            batch_size_latched -
                            (group_record_count - records_to_batch_end);
                    end else begin
                        records_to_batch_end <=
                            records_to_batch_end - group_record_count;
                        if ((groups_remaining == 1) &&
                            (group_record_count != 0)) begin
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
