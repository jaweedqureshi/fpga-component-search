module record_comparator (
    input  logic         clk,
    input  logic         rst_n,
    input  logic         in_valid,
    // Packed 64-byte record: category [511:496], MPN [495:384],
    // IEEE-754 FP64 param2 [383:320], param1 [319:256], param0 [255:192],
    // SKU [191:160], flags [159:16], and supplier [15:0].
    input  logic [511:0] record_data,
    input  logic         category_en,
    input  logic [15:0]  category_query,
    input  logic [111:0] mpn_query,
    input  logic [111:0] mpn_mask,
    input  logic         param0_en,
    input  logic [63:0]  param0_min,
    input  logic [63:0]  param0_max,
    input  logic         param1_en,
    input  logic [63:0]  param1_min,
    input  logic [63:0]  param1_max,
    input  logic         param2_en,
    input  logic [63:0]  param2_min,
    input  logic [63:0]  param2_max,
    input  logic         sku_en,
    input  logic [31:0]  sku_query,
    input  logic [31:0]  sku_mask,
    input  logic [143:0] flags_value,
    input  logic [143:0] flags_mask,
    input  logic         supplier_en,
    input  logic [15:0]  supplier_query,
    input  logic         dual_hit_en,
    output logic         out_valid,
    output logic         out_match
);
    logic compare_now;
    logic category_match;
    logic mpn_match;
    logic sku_match;
    logic part_number_match;
    logic flags_match;
    logic supplier_match;
    logic stage1_valid;
    logic stage1_match;

    function automatic logic fp64_is_nan(input logic [62:0] value_bits);
        fp64_is_nan = (&value_bits[62:52]) && (|value_bits[51:0]);
    endfunction

    function automatic logic fp64_le(
        input logic [63:0] left_bits,
        input logic [63:0] right_bits
    );
        logic left_zero;
        logic right_zero;
        begin
            left_zero = (left_bits[62:0] == 63'd0);
            right_zero = (right_bits[62:0] == 63'd0);
            if (fp64_is_nan(left_bits[62:0]) ||
                fp64_is_nan(right_bits[62:0])) begin
                fp64_le = 1'b0;
            end else if (left_zero && right_zero) begin
                fp64_le = 1'b1;
            end else if (left_bits[63] != right_bits[63]) begin
                fp64_le = left_bits[63];
            end else if (!left_bits[63]) begin
                fp64_le = left_bits[62:0] <= right_bits[62:0];
            end else begin
                fp64_le = left_bits[62:0] >= right_bits[62:0];
            end
        end
    endfunction

    function automatic logic in_range(
        input logic [63:0] value_bits,
        input logic [63:0] min_bits,
        input logic [63:0] max_bits
    );
        begin
            in_range = fp64_le(min_bits, value_bits) &&
                       fp64_le(value_bits, max_bits);
        end
    endfunction

    always_comb begin
        category_match =
            !category_en || (record_data[511:496] == category_query);
        mpn_match =
            (record_data[495:384] & mpn_mask) == (mpn_query & mpn_mask);
        sku_match =
            (record_data[191:160] & sku_mask) == (sku_query & sku_mask);
        if (dual_hit_en) begin
            part_number_match = ((|mpn_mask) && mpn_match) ||
                                (sku_en && (|sku_mask) && sku_match);
        end else begin
            part_number_match = mpn_match && (!sku_en || sku_match);
        end
        flags_match =
            (record_data[159:16] & flags_mask) ==
            (flags_value & flags_mask);
        supplier_match =
            !supplier_en || (record_data[15:0] == supplier_query);

        compare_now =
            category_match && part_number_match &&
            (!param0_en ||
             in_range(record_data[255:192], param0_min, param0_max)) &&
            (!param1_en ||
             in_range(record_data[319:256], param1_min, param1_max)) &&
            (!param2_en ||
             in_range(record_data[383:320], param2_min, param2_max)) &&
            flags_match && supplier_match;
    end

    always_ff @(posedge clk) begin
        if (!rst_n) begin
            stage1_valid <= 1'b0;
            stage1_match <= 1'b0;
            out_valid <= 1'b0;
            out_match <= 1'b0;
        end else begin
            stage1_valid <= in_valid;
            stage1_match <= in_valid && compare_now;
            out_valid <= stage1_valid;
            out_match <= stage1_valid && stage1_match;
        end
    end
endmodule
