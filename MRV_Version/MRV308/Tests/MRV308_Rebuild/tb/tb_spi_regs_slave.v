// MRV308_Rebuild - directed testbench for rtl/spi_regs_slave.v (Icarus, -g2005).
// STATUS: written offline 2026-12-03; 2026-12-04 PASS in Icarus Verilog 13.0.
//
// Model: 62.5 MHz core clock; a mode-3 SPI master whose SCK half period and phase relative
// to the core clock are parameters of each transaction; a register-file model that answers
// bus_rd exactly like the top level (address captured on the cycle after bus_rd, data
// registered one cycle later and then held; X before that, so a too-early capture shows up)
// and a FIFO model at 0x1000 whose head is popped by bus_pop.
// Scenarios:
//   A write 4 bytes, auto-increment          B read 8 bytes at ~10.4 MHz and at 1 MHz
//   C single-byte reads at odd addresses     D FIFO read: pops in order, no increment
//   E FIFO write: no increment               F snapshot pulse exactly once
//   G events read-and-clear; no clear when the 2nd byte is never clocked
//   H CS abort mid-byte -> aborted counter, next transaction clean
//   I MISO output enable follows the raw CS pin combinationally
//   J transactions counter                   K SCK phase sweep at the 10.4 MHz limit
`timescale 1ns/1ps
module tb_spi_regs_slave;

reg clk = 0;
always #8 clk = ~clk;                         // 62.5 MHz
reg rst = 1;

reg sck = 1, mosi = 0, cs_n = 1;
wire miso, miso_oe;
wire [15:0] bus_addr;
wire bus_rd, bus_pop, bus_wr, snapshot, events_clear;
wire [7:0] bus_wdata, events_clear_mask;
reg  [7:0] bus_rdata = 8'hxx;
reg  [7:0] events = 8'h00;
wire [15:0] transactions, aborted;

spi_regs_slave #(.FIFO_BASE(16'h1000), .RD_LATENCY(2)) dut (
    .clk(clk), .rst(rst), .spi_sck(sck), .spi_mosi(mosi), .spi_cs_n(cs_n),
    .spi_miso(miso), .spi_miso_oe(miso_oe),
    .bus_addr(bus_addr), .bus_rd(bus_rd), .bus_rdata(bus_rdata), .bus_pop(bus_pop),
    .bus_wr(bus_wr), .bus_wdata(bus_wdata), .snapshot(snapshot),
    .events(events), .events_clear(events_clear), .events_clear_mask(events_clear_mask),
    .transactions(transactions), .aborted(aborted));

// ------------------------------------------------------------------ register-file model
reg [7:0] mem [0:65535];
reg [7:0] fifo [0:255];
integer   fifo_head = 0;
reg [15:0] rd_addr_q = 0;
reg        rd_q = 0;
integer   n_wr = 0, n_pop = 0, n_snap = 0, n_evclr = 0;
reg [15:0] wr_addr_log [0:255];
reg [7:0]  wr_data_log [0:255];
reg [7:0]  last_clear_mask = 0;
integer   errors = 0;

always @(posedge clk) begin
    rd_q <= bus_rd;
    if (bus_rd) begin rd_addr_q <= bus_addr; bus_rdata <= 8'hxx; end
    if (rd_q) bus_rdata <= (rd_addr_q[15:12] == 4'h1) ? fifo[fifo_head[7:0]] : mem[rd_addr_q];
    if (bus_pop) begin
        if (bus_addr[15:12] != 4'h1) begin $display("ERROR pop outside the FIFO region: %h", bus_addr); errors = errors + 1; end
        fifo_head = fifo_head + 1; n_pop = n_pop + 1;
    end
    if (bus_wr) begin
        wr_addr_log[n_wr[7:0]] = bus_addr; wr_data_log[n_wr[7:0]] = bus_wdata; n_wr = n_wr + 1;
        if (bus_addr[15:12] != 4'h1) mem[bus_addr] <= bus_wdata;
    end
    if (snapshot) n_snap = n_snap + 1;
    if (events_clear) begin n_evclr = n_evclr + 1; last_clear_mask = events_clear_mask; end
end

// ------------------------------------------------------------------ SPI master (mode 3)
real half = 48.0;                             // ns; 48 ns = 10.4 MHz, the documented limit
real phase = 0.0;                             // extra delay before CS, sweeps the clock phase

task check(input cond, input [8*64-1:0] what);
    begin if (!cond) begin $display("ERROR %0s (t=%0t)", what, $time); errors = errors + 1; end end
endtask

task cs_low; begin #(phase); cs_n = 0; #(half); end endtask
task cs_high; begin #(half); cs_n = 1; #(half * 2); end endtask

// one byte: SCK low, drive MOSI, sample MISO at the rising edge (as the GD32 SPI does)
task xfer(input [7:0] o, output [7:0] i);
    integer b;
    begin
        for (b = 7; b >= 0; b = b - 1) begin
            sck = 0; mosi = o[b]; #(half);
            i[b] = miso;
            sck = 1; #(half);
        end
    end
endtask

reg [7:0] rx;
task rd(input [15:0] a, input integer n, output [8*256-1:0] out);
    integer k;
    begin
        cs_low;
        xfer(8'h53, rx); xfer(a[15:8], rx); xfer(a[7:0], rx); xfer(8'h00, rx);
        out = 0;
        for (k = 0; k < n; k = k + 1) begin xfer(8'h00, rx); out[8*k +: 8] = rx; end
        cs_high;
    end
endtask
task wr(input [15:0] a, input integer n, input [8*64-1:0] data);
    integer k;
    begin
        cs_low;
        xfer(8'h45, rx); xfer(a[15:8], rx); xfer(a[7:0], rx);
        for (k = 0; k < n; k = k + 1) xfer(data[8*k +: 8], rx);
        cs_high;
    end
endtask

// ------------------------------------------------------------------ scenarios
reg [8*256-1:0] got;
integer i, k, base_wr, t0, ph;
initial begin
`ifdef DUMP
    $dumpfile("tb_spi_regs_slave.vcd"); $dumpvars(0, tb_spi_regs_slave);
`endif
    for (i = 0; i < 65536; i = i + 1) mem[i] = i[7:0] ^ i[15:8] ^ 8'h5A;
    for (i = 0; i < 256; i = i + 1) fifo[i] = 8'hC0 + i[7:0];
    repeat (5) @(posedge clk); rst = 0; repeat (5) @(posedge clk);

    // I: MISO enable follows CS combinationally
    check(miso_oe == 0, "I: miso_oe low while CS high");
    cs_n = 0; #1; check(miso_oe == 1, "I: miso_oe high immediately after CS low");
    cs_n = 1; #1; check(miso_oe == 0, "I: miso_oe low immediately after CS high");
    #200;

    // A: write with auto-increment
    base_wr = n_wr;
    wr(16'h0100, 4, {8'h44, 8'h33, 8'h22, 8'h11});
    check(n_wr - base_wr == 4, "A: four bus writes");
    for (k = 0; k < 4; k = k + 1) begin
        check(wr_addr_log[base_wr + k] == 16'h0100 + k, "A: write address increments");
        check(wr_data_log[base_wr + k] == 8'h11 * (k + 1), "A: write data");
    end

    // B: 8-byte reads at the speed limit and slowly
    for (k = 0; k < 2; k = k + 1) begin
        half = (k == 0) ? 48.0 : 500.0;
        rd(16'h0200, 8, got);
        for (i = 0; i < 8; i = i + 1)
            check(got[8*i +: 8] === mem[16'h0200 + i], k == 0 ? "B: read data at 10.4 MHz" : "B: read data at 1 MHz");
    end
    half = 48.0;
    // read back what A wrote
    rd(16'h0100, 4, got);
    check(got[31:0] === 32'h44332211, "A/B: read-back of written bytes");

    // C: single-byte reads
    for (k = 0; k < 4; k = k + 1) begin
        rd(16'h0301 + 16'd7 * k, 1, got);
        check(got[7:0] === mem[16'h0301 + 16'd7 * k], "C: single-byte read");
    end

    // D: FIFO read pops in order, address does not move
    t0 = n_pop; fifo_head = 0;
    rd(16'h1000, 5, got);
    for (i = 0; i < 5; i = i + 1) check(got[8*i +: 8] === 8'hC0 + i, "D: FIFO bytes in order");
    check(n_pop - t0 == 5, "D: exactly 5 pops");

    // E: FIFO write keeps the address
    base_wr = n_wr;
    wr(16'h1800, 3, {8'h03, 8'h02, 8'h01});
    check(n_wr - base_wr == 3, "E: three FIFO writes");
    for (k = 0; k < 3; k = k + 1) check(wr_addr_log[base_wr + k] == 16'h1800, "E: FIFO write address constant");

    // F: snapshot
    t0 = n_snap;
    cs_low; xfer(8'h5A, rx); cs_high;
    repeat (4) @(posedge clk);
    check(n_snap - t0 == 1, "F: one snapshot pulse");

    // G: events read-and-clear
    events = 8'hA5; t0 = n_evclr;
    cs_low; xfer(8'h3C, rx); xfer(8'h00, rx); cs_high;
    repeat (4) @(posedge clk);
    check(rx === 8'hA5, "G: events byte");
    check(n_evclr - t0 == 1 && last_clear_mask == 8'hA5, "G: cleared exactly the bits that were read");
    t0 = n_evclr;
    cs_low; xfer(8'h3C, rx); cs_high;           // master never clocks the events byte
    repeat (4) @(posedge clk);
    check(n_evclr == t0, "G: no clear when the events byte was not read");
    events = 8'h00;

    // H: abort in the middle of a byte, then a clean transaction
    t0 = aborted;
    cs_low;
    for (i = 0; i < 3; i = i + 1) begin sck = 0; mosi = 1; #(half); sck = 1; #(half); end
    cs_high;
    repeat (4) @(posedge clk);
    check(aborted == t0 + 1, "H: aborted counter");
    rd(16'h0200, 2, got);
    check(got[15:0] === {mem[16'h0201], mem[16'h0200]}, "H: clean read after an abort");

    // J: transaction counter
    t0 = transactions;
    rd(16'h0000, 1, got); wr(16'h0400, 1, 8'h00);
    repeat (4) @(posedge clk);
    check(transactions == t0 + 2, "J: transactions counter");

    // K: phase sweep at the speed limit (SCK edges at every offset against the 16 ns clock)
    for (ph = 0; ph < 16; ph = ph + 1) begin
        phase = ph; half = 48.0;
        rd(16'h0700 + ph, 4, got);
        for (i = 0; i < 4; i = i + 1) check(got[8*i +: 8] === mem[16'h0700 + ph + i], "K: read at phase offset");
        wr(16'h2000 + ph, 1, 8'h00 + ph);          // outside the FIFO region (0x2xxx)
        rd(16'h2000 + ph, 1, got);
        check(got[7:0] === ph, "K: write/read at phase offset");
    end
    phase = 0;

    if (errors == 0) $display("tb_spi_regs_slave: all scenarios -> PASS");
    else $display("tb_spi_regs_slave: %0d errors -> FAIL", errors);
    $finish;
end

initial begin #50_000_000; $display("TIMEOUT -> FAIL"); $finish; end
endmodule
