module record_bank #(
    parameter int DEPTH = 6250,
    parameter int ADDR_WIDTH = (DEPTH <= 1) ? 1 : $clog2(DEPTH)
) (
    input  logic                  clk,
    input  logic                  rst_n,
    input  logic                  wr_en,
    input  logic [ADDR_WIDTH-1:0] wr_addr,
    // Each address stores one complete 64-byte packed record.
    input  logic [511:0]          wr_data,
    input  logic                  rd_en,
    input  logic [ADDR_WIDTH-1:0] rd_addr,
    output logic                  rd_valid,
    output logic [511:0]          rd_data
);
    // Leave memory and read-data register unreset for synchronous RAM inference.
    (* ram_style = "block" *) logic [511:0] records [0:DEPTH-1];

    always_ff @(posedge clk) begin
        if (!rst_n) begin
            rd_valid <= 1'b0;
        end else begin
            if (wr_en) begin
                records[wr_addr] <= wr_data;
            end
            // This register is the bank's one-cycle synchronous read stage.
            rd_valid <= rd_en;
            if (rd_en) begin
                rd_data <= records[rd_addr];
            end
        end
    end
endmodule
