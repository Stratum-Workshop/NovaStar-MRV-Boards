// MRV308_Rebuild SPI slave for the GD32 link (docs/03 §1). Verilog-2001.
//
// STATUS: written offline 2026-12-03. 2026-12-04: tb_spi_regs_slave PASS in Icarus Verilog 13.0; synthesizes in HqFPGA 3.0.5 (-infer_rom off). Not yet on hardware.
//
// * SPI mode 3, MSB first, chip select = GD32 PA4 -> FPGA P8 (active low).
// * MISO is released (high-Z) combinationally from the raw CS pin, because the
//   bus is shared with the external GD25Q32 Flash.
// * All logic runs in the 62.5 MHz core domain: SCK/MOSI/CS pass through
//   2-flop synchronisers. MISO is updated right after each detected RISING
//   edge (the master samples on rising edges in mode 3), which leaves about
//   one SCK period minus ~4 core cycles of setup at the master.
//   Limits: SCK <= 10.5 MHz and SCK high/low time >= 40 ns.
//
// Commands
//   53 AH AL 00 <data out...>   READ  (auto-increment; FIFO region pops per byte)
//   45 AH AL <data in...>       WRITE (auto-increment; FIFO region pushes per byte)
//   5A                          SNAPSHOT pulse (atomic counter latch)
//   3C 00                       EVENTS: 2nd byte returns events; read bits are cleared
//
// Register-file bus (core clock domain)
//   bus_rd    : peek request; bus_rdata must be valid RD_LATENCY cycles later
//   bus_pop   : the byte at bus_addr was consumed by the master (FIFO ports only)
//   bus_wr    : write bus_wdata to bus_addr
module spi_regs_slave #(
    parameter [15:0] FIFO_BASE = 16'h1000,   // [FIFO_BASE, FIFO_BASE+0x0FFF] = FIFO ports
    parameter RD_LATENCY = 2
)(
    input  wire        clk,
    input  wire        rst,
    // pins
    input  wire        spi_sck,
    input  wire        spi_mosi,
    input  wire        spi_cs_n,
    output wire        spi_miso,       // to a tristate pad: drive only when spi_miso_oe
    output wire        spi_miso_oe,
    // register bus
    output reg  [15:0] bus_addr = 0,
    output reg         bus_rd = 0,
    input  wire [7:0]  bus_rdata,
    output reg         bus_pop = 0,
    output reg         bus_wr = 0,
    output reg  [7:0]  bus_wdata = 0,
    output reg         snapshot = 0,
    input  wire [7:0]  events,
    output reg         events_clear = 0,
    output reg  [7:0]  events_clear_mask = 0,
    // diagnostics
    output reg  [15:0] transactions = 0,
    output reg  [15:0] aborted = 0      // CS rose in the middle of a byte
);

localparam CMD_READ = 8'h53, CMD_WRITE = 8'h45, CMD_SNAP = 8'h5A, CMD_EVENTS = 8'h3C;

reg [2:0] sck_s = 3'b111, mosi_s = 0, cs_s = 3'b111;
wire sck_rise = (sck_s[2:1] == 2'b01);
wire cs_act   = !cs_s[1];
wire cs_start = (cs_s[2:1] == 2'b10);
wire cs_end   = (cs_s[2:1] == 2'b01);

reg [2:0]  bit_cnt = 0;            // bits received in the current byte
reg [2:0]  byte_cnt = 0;           // saturates at 4
reg [6:0]  in_sr = 0;
reg [7:0]  out_sr = 0;
reg [7:0]  cmd = 0;
reg [7:0]  addr_hi = 0;
reg [15:0] rw_addr = 0;
reg [7:0]  pf_data = 0;            // prefetched read byte
reg [3:0]  peek_delay = 0;         // >0: a peek is scheduled
reg [RD_LATENCY:0] rd_pipe = 0;
reg        ev_loaded = 0;

wire [7:0] byte_in   = {in_sr, mosi_s[1]};           // value on the 8th rising edge
wire       is_fifo   = (rw_addr[15:12] == FIFO_BASE[15:12]);

assign spi_miso_oe = !spi_cs_n;                      // raw pin: immediate release
assign spi_miso    = out_sr[7];

always @(posedge clk) begin
    sck_s  <= {sck_s[1:0],  spi_sck};
    mosi_s <= {mosi_s[1:0], spi_mosi};
    cs_s   <= {cs_s[1:0],   spi_cs_n};

    bus_rd <= 0; bus_pop <= 0; bus_wr <= 0; snapshot <= 0; events_clear <= 0;

    // read-data capture pipeline
    rd_pipe <= {rd_pipe[RD_LATENCY-1:0], bus_rd};
    if (rd_pipe[RD_LATENCY]) pf_data <= bus_rdata;

    // scheduled peek (delayed so that a preceding pop has taken effect)
    if (peek_delay != 0) begin
        peek_delay <= peek_delay - 4'd1;
        if (peek_delay == 4'd1) begin bus_rd <= 1; bus_addr <= rw_addr; end
    end

    if (rst) begin
        bit_cnt <= 0; byte_cnt <= 0; out_sr <= 0; cmd <= 0; peek_delay <= 0; ev_loaded <= 0;
        transactions <= 0; aborted <= 0;
    end else if (cs_start) begin
        bit_cnt <= 0; byte_cnt <= 0; out_sr <= 0; cmd <= 0; peek_delay <= 0; ev_loaded <= 0;
    end else if (cs_end) begin
        transactions <= transactions + 16'd1;
        if (bit_cnt != 0) aborted <= aborted + 16'd1;
    end else if (cs_act && sck_rise) begin
        in_sr   <= byte_in[6:0];
        bit_cnt <= bit_cnt + 3'd1;
        out_sr  <= {out_sr[6:0], 1'b0};

        // first bit of a data byte has just been sampled by the master -> consumed
        if (bit_cnt == 3'd0) begin
            if (cmd == CMD_READ && byte_cnt == 3'd4) begin
                if (is_fifo) begin bus_pop <= 1; bus_addr <= rw_addr; end
                else rw_addr <= rw_addr + 16'd1;
                peek_delay <= 4'd3;                          // prefetch the next byte
            end
            if (cmd == CMD_EVENTS && ev_loaded) begin
                events_clear <= 1; ev_loaded <= 0;
            end
        end

        if (bit_cnt == 3'd7) begin                            // byte complete
            if (byte_cnt != 3'd4) byte_cnt <= byte_cnt + 3'd1;
            case (byte_cnt)
            3'd0: begin
                cmd <= byte_in;
                if (byte_in == CMD_SNAP) snapshot <= 1;
                if (byte_in == CMD_EVENTS) begin
                    out_sr <= events; events_clear_mask <= events; ev_loaded <= 1;
                end
            end
            3'd1: addr_hi <= byte_in;
            3'd2: begin
                rw_addr <= {addr_hi, byte_in};
                if (cmd == CMD_READ) begin bus_rd <= 1; bus_addr <= {addr_hi, byte_in}; end
            end
            default: begin                                     // byte 3 or later
                if (cmd == CMD_READ) begin
                    out_sr <= pf_data;                         // next byte goes out from now on
                    if (byte_cnt == 3'd3) byte_cnt <= 3'd4;
                end else if (cmd == CMD_WRITE) begin
                    bus_wr <= 1; bus_addr <= rw_addr; bus_wdata <= byte_in;
                    if (!is_fifo) rw_addr <= rw_addr + 16'd1;
                end
            end
            endcase
        end
    end
end

endmodule
