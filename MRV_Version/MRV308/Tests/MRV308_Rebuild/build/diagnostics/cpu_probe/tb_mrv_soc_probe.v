// MRV308_Rebuild: mrv_soc with the real firmware (fpga_fw/build/fw_lane*.hex) on rv32_core.
// Icarus Verilog, -g2005. Run with tb/run_mrv_soc.ps1 (builds the firmware first).
//
// The bench plays the GD32 (SPI register bus, same timing contract as mrv308_rebuild_top) and the
// network peer (RX stream in, TX stream captured). It checks, through the RTL:
//   boot and defaults in the window; static address from the GD32 configuration;
//   ARP reply; ICMP echo reply (IP and ICMP checksums recomputed here);
//   mailbox RX through the RX ring, SPI pops from 0x1800, RX_DONE pending override;
//   TCP passive open, data into the slot ring, RX_AVAIL / TX_FREE overrides, SPI pops and
//   pushes, TX_COMMIT, CLOSE with the CMD_BUSY pending bit, FIN;
//   no CPU trap / restart during the run.
`timescale 1ns/1ps
module tb_mrv_soc;

reg clk = 0, rx_clk = 0, tx_clk = 0;
always #8 clk = ~clk;          // 62.5 MHz core
always #4 rx_clk = ~rx_clk;    // 125 MHz
always #4.1 tx_clk = ~tx_clk;  // 125 MHz, slightly off, so the CDC is not phase-locked
reg rst = 1, rx_rst = 1, tx_rst = 1;

// microseconds: 62 or 63 core cycles
reg [47:0] uptime_us = 48'd5000000;
reg [5:0]  us_div = 0;
reg        us_odd = 0;
always @(posedge clk) begin
    if (us_div == (us_odd ? 6'd62 : 6'd61)) begin us_div <= 0; us_odd <= ~us_odd; uptime_us <= uptime_us + 1; end
    else us_div <= us_div + 1;
end

reg  [15:0] bus_addr = 0;
reg         bus_rd = 0, bus_pop = 0, bus_wr = 0;
reg  [7:0]  bus_wdata = 0;
wire [31:0] spi_word;
wire [7:0]  spi_fbyte;
wire [7:0]  net_ctrl, ev_cpu;
wire [31:0] local_ip;
wire [47:0] fp_seen_mac;
wire        fp_seen_valid, rx_drop;
wire [15:0] cpu_restarts;
reg  [7:0]  rx_tdata = 0;
reg         rx_tvalid = 0, rx_tlast = 0;
wire [7:0]  tx_tdata;
wire        tx_tvalid, tx_tlast;

mrv_soc #(.INIT0("../fpga_fw/build/fw_lane0.hex"), .INIT1("../fpga_fw/build/fw_lane1.hex"),
          .INIT2("../fpga_fw/build/fw_lane2.hex"), .INIT3("../fpga_fw/build/fw_lane3.hex"),
          .INITB0("../fpga_fw/build/fw_lane0b.hex"), .INITB1("../fpga_fw/build/fw_lane1b.hex"),
          .INITB2("../fpga_fw/build/fw_lane2b.hex"), .INITB3("../fpga_fw/build/fw_lane3b.hex")) dut (
    .clk(clk), .rst(rst), .uptime_us(uptime_us),
    .bus_addr(bus_addr), .bus_rd(bus_rd), .bus_pop(bus_pop), .bus_wr(bus_wr), .bus_wdata(bus_wdata),
    .spi_word(spi_word), .spi_fbyte(spi_fbyte),
    .net_ctrl(net_ctrl), .local_ip(local_ip), .fp_seen_mac(fp_seen_mac), .fp_seen_valid(fp_seen_valid),
    .fp_peer_ip(32'd0), .ev_cpu(ev_cpu), .ev_clear(1'b0), .ev_clear_mask(8'd0), .cpu_restarts(cpu_restarts), .debug_hold(1'b0), .probe_addr(13'd0),
    .rx_clk(rx_clk), .rx_rst(rx_rst), .rx_tdata(rx_tdata), .rx_tvalid(rx_tvalid), .rx_tlast(rx_tlast),
    .rx_tuser(1'b0), .rx_drop(rx_drop),
    .tx_clk(tx_clk), .tx_rst(tx_rst), .tx_tdata(tx_tdata), .tx_tvalid(tx_tvalid), .tx_tlast(tx_tlast),
    .tx_tready(1'b1));

integer checks = 0, fails = 0;
// last instruction fetch addresses, printed at the first failure (map with fpga_fw/build/fw.lst)
reg [31:0] pc_hist [0:15];
reg [3:0]  pc_i = 0;
always @(posedge clk) if (dut.mem_valid && dut.mem_instr && dut.mem_ready) begin pc_hist[pc_i] <= dut.mem_addr; pc_i <= pc_i + 1; end
task dump_pc; integer k; begin for (k = 0; k < 16; k = k + 1) $write("%h ", pc_hist[(pc_i + k) % 16]); $display(""); end endtask
task check(input ok, input [8*80-1:0] what);
    begin
        checks = checks + 1;
        if (!ok) begin fails = fails + 1; $display("FAIL @%0t: %0s", $time, what); if (fails == 1) dump_pc; end
    end
endtask

// ------------------------------------------------------------------ TX capture
reg  [7:0]  capm [0:65535];
integer     fstart [0:255];
integer     flen [0:255];
integer     nfr = 0, cap_i = 0, cur_start = 0;
always @(posedge tx_clk) if (tx_tvalid) begin
    capm[cap_i] = tx_tdata;
    cap_i = cap_i + 1;
    if (tx_tlast) begin
        fstart[nfr] = cur_start; flen[nfr] = cap_i - cur_start;
        nfr = nfr + 1; cur_start = cap_i;
    end
end
integer seen = 0;                 // frames already examined
integer fb;                       // start of the frame under test
integer fl;
task next_frame(input integer timeout_cycles, output ok);
    integer k;
    begin
        k = 0;
        while (nfr <= seen && k < timeout_cycles) begin @(posedge clk); k = k + 1; end
        ok = (nfr > seen);
        if (ok) begin fb = fstart[seen]; fl = flen[seen]; seen = seen + 1; end
    end
endtask
function [15:0] c16(input integer o); c16 = {capm[fb + o], capm[fb + o + 1]}; endfunction
function [31:0] c32(input integer o); c32 = {capm[fb + o], capm[fb + o + 1], capm[fb + o + 2], capm[fb + o + 3]}; endfunction
function [15:0] csum_cap(input integer from, input integer n, input [31:0] init);
    reg [31:0] s; integer i;
    begin
        s = init;
        for (i = 0; i + 1 < n; i = i + 2) s = s + {capm[fb + from + i], capm[fb + from + i + 1]};
        if (n % 2) s = s + {capm[fb + from + n - 1], 8'd0};
        while (s[31:16] != 0) s = s[15:0] + s[31:16];
        csum_cap = s[15:0];
    end
endfunction
// IPv4 frame of protocol p with a valid IP header and L4 checksum
function ip_valid(input [7:0] p);
    reg [31:0] ps; integer tot;
    begin
        tot = c16(16);
        ps = c16(26) + c16(28) + c16(30) + c16(32) + p + (tot - 20);
        ip_valid = (c16(12) == 16'h0800) && (capm[fb + 14] == 8'h45) && (capm[fb + 23] == p) &&
                   (csum_cap(14, 20, 0) == 16'hFFFF) && (14 + tot == fl) &&
                   (csum_cap(34, tot - 20, p == 1 ? 32'd0 : ps) == 16'hFFFF);
    end
endfunction

// ------------------------------------------------------------------ RX frame builder / injector
reg  [7:0] fr [0:1599];
integer    frl;
task f16(input integer o, input [15:0] v); begin fr[o] = v[15:8]; fr[o + 1] = v[7:0]; end endtask
task f32(input integer o, input [31:0] v); begin f16(o, v[31:16]); f16(o + 2, v[15:0]); end endtask
function [15:0] csum_fr(input integer from, input integer n, input [31:0] init);
    reg [31:0] s; integer i;
    begin
        s = init;
        for (i = 0; i + 1 < n; i = i + 2) s = s + {fr[from + i], fr[from + i + 1]};
        if (n % 2) s = s + {fr[from + n - 1], 8'd0};
        while (s[31:16] != 0) s = s[15:0] + s[31:16];
        csum_fr = s[15:0];
    end
endfunction
localparam [47:0] BMAC = 48'h024D52560308, PMAC = 48'h001122334455;
localparam [31:0] BIP = 32'hC0A80132, PIP = 32'hC0A8010A;
task eth(input [47:0] dst, input [15:0] typ);
    begin f16(0, dst[47:32]); f32(2, dst[31:0]); f16(6, PMAC[47:32]); f32(8, PMAC[31:0]); f16(12, typ); end
endtask
// IP header for an L4 part already at 34..34+l4-1; checksum offset ck in the L4 part (pseudo unless ICMP)
task ip(input [7:0] p, input integer l4, input integer ck);
    reg [31:0] ps;
    begin
        fr[14] = 8'h45; fr[15] = 0; f16(16, 20 + l4); f16(18, 16'h2222); f16(20, 16'h4000); fr[22] = 64; fr[23] = p;
        f16(24, 0); f32(26, PIP); f32(30, BIP);
        f16(24, ~csum_fr(14, 20, 0));
        ps = (p == 1) ? 0 : (PIP[31:16] + PIP[15:0] + BIP[31:16] + BIP[15:0] + p + l4);
        f16(34 + ck, 0); f16(34 + ck, ~csum_fr(34, l4, ps));
        frl = 34 + l4;
    end
endtask
task inject;
    integer i;
    begin
        while (frl < 60) begin fr[frl] = 8'h5A; frl = frl + 1; end
        @(posedge rx_clk);
        for (i = 0; i < frl; i = i + 1) begin
            rx_tdata <= fr[i]; rx_tvalid <= 1; rx_tlast <= (i == frl - 1);
            @(posedge rx_clk);
        end
        rx_tvalid <= 0; rx_tlast <= 0;
        repeat (12) @(posedge rx_clk);
    end
endtask
task tcp_seg(input [15:0] sp, input [15:0] dp, input [31:0] seq, input [31:0] ack, input [7:0] flg,
             input integer nd, input [8*8-1:0] data);
    integer hl, i;
    begin
        eth(BMAC, 16'h0800);
        hl = (flg & 8'h02) ? 24 : 20;
        f16(34, sp); f16(36, dp); f32(38, seq); f32(42, ack); fr[46] = (hl / 4) << 4; fr[47] = flg;
        f16(48, 16'd64240); f16(50, 0); f16(52, 0);
        if (hl == 24) begin fr[54] = 2; fr[55] = 4; f16(56, 16'd1460); end
        for (i = 0; i < nd; i = i + 1) fr[34 + hl + i] = data[8 * (nd - 1 - i) +: 8];
        ip(8'd6, hl + nd, 16);
        inject;
    end
endtask

// ------------------------------------------------------------------ GD32 side (SPI register bus)
task spi_wr(input [15:0] a, input [7:0] d);
    begin
        @(posedge clk); bus_addr <= a; bus_wdata <= d; bus_wr <= 1;
        @(posedge clk); bus_wr <= 0;
        repeat (3) @(posedge clk);
    end
endtask
task spi_rd(input [15:0] a, output [31:0] w);       // the window word holding address a
    begin
        @(posedge clk); bus_addr <= a; bus_rd <= 1;
        @(posedge clk); bus_rd <= 0;
        #1 w = spi_word;
        repeat (2) @(posedge clk);
    end
endtask
task spi_pop(input [15:0] a, output [7:0] b);       // FIFO port: peek, then pop
    begin
        @(posedge clk); bus_addr <= a; bus_rd <= 1;
        @(posedge clk); bus_rd <= 0;
        #1 b = spi_fbyte;
        @(posedge clk); bus_pop <= 1;
        @(posedge clk); bus_pop <= 0;
        repeat (2) @(posedge clk);
    end
endtask
task poll(input [15:0] a, input [31:0] mask, input [31:0] want, input integer max_us, output ok);
    reg [31:0] w; integer k;
    begin
        ok = 0;
        for (k = 0; k < max_us && !ok; k = k + 1) begin
            spi_rd(a, w);
            if ((w & mask) == want) ok = 1;
            else repeat (62) @(posedge clk);
        end
    end
endtask

// ------------------------------------------------------------------ test sequence
reg ok; reg [31:0] w; reg [7:0] b0, b1, b2; reg [31:0] iss; integer i;
initial begin
`ifdef DUMP
    $dumpfile("tb_mrv_soc.vcd"); $dumpvars(0, tb_mrv_soc);
`endif
    repeat (20) @(posedge clk);
    rst = 0; rx_rst = 0; tx_rst = 0;

    // ---- boot: defaults appear in the window
    poll(16'h0104, 32'hFFFF00FF, 32'h0308000E, 20000, ok);
    check(ok, "firmware boot: MAC_LO 03:08 and HOSTNAME_LEN 14 in the window");
    spi_rd(16'h0100, w); check(w == 32'h024D5256, "MAC_HI default");
    spi_rd(16'h0108, w); check(w == 32'h4D525633, "HOSTNAME 'MRV3'");
    spi_rd(16'h0504, w); check(w == 32'h0, "LISTEN_EN 0 after boot");

    // ---- GD32 configuration: static only, then enable
    spi_wr(16'h0128, 8'hC0); spi_wr(16'h0129, 8'hA8); spi_wr(16'h012A, 8'h01); spi_wr(16'h012B, 8'h32);
    spi_wr(16'h012C, 8'hFF); spi_wr(16'h012D, 8'hFF); spi_wr(16'h012E, 8'hFF); spi_wr(16'h012F, 8'h00);
    spi_wr(16'h0130, 8'hC0); spi_wr(16'h0131, 8'hA8); spi_wr(16'h0132, 8'h01); spi_wr(16'h0133, 8'h01);
    spi_wr(16'h0107, 8'h55);                                   // HOSTNAME_LEN is read-only
    spi_wr(16'h0106, 8'h05);
    check(net_ctrl == 8'h05, "NET_CTRL register");
    i = 0; while (local_ip != BIP && i < 2000000) begin @(posedge clk); i = i + 1; end
    check(local_ip == BIP, "static address applied (LOCAL_IP)");
    poll(16'h0140, 32'hFFFF0000, 32'h07020000, 3000, ok);
    check(ok, "DHCP window: STATIC, source 2");
    spi_rd(16'h0104, w); check(w[7:0] == 8'd14, "HOSTNAME_LEN not writable by the GD32");

    // ---- ARP
    eth(48'hFFFFFFFFFFFF, 16'h0806);
    f16(14, 1); f16(16, 16'h0800); fr[18] = 6; fr[19] = 4; f16(20, 1);
    f16(22, PMAC[47:32]); f32(24, PMAC[31:0]); f32(28, PIP); f16(32, 0); f32(34, 0); f32(38, BIP);
    frl = 42; inject;
    next_frame(400000, ok);
    check(ok && fl == 42, "ARP reply sent");
    if (ok) begin
        check(c16(12) == 16'h0806 && c16(20) == 2 && {c16(0), c32(2)} == PMAC && {c16(6), c32(8)} == BMAC, "ARP reply header");
        check({c16(22), c32(24)} == BMAC && c32(28) == BIP && {c16(32), c32(34)} == PMAC && c32(38) == PIP, "ARP reply body");
    end

    // ---- ICMP echo, 57-byte payload (odd)
    eth(BMAC, 16'h0800);
    fr[34] = 8; fr[35] = 0; f16(36, 0); f16(38, 16'hBEEF); f16(40, 16'h0007);
    for (i = 0; i < 57; i = i + 1) fr[42 + i] = i * 3 + 1;
    ip(8'd1, 65, 2); inject;
    next_frame(400000, ok);
    check(ok && ip_valid(8'd1), "echo reply: valid IP header and ICMP checksum");
    if (ok) begin
        check(capm[fb + 34] == 0 && c16(38) == 16'hBEEF && c16(40) == 7 && c32(26) == BIP && c32(30) == PIP, "echo reply fields");
        ok = 1; for (i = 0; i < 57; i = i + 1) if (capm[fb + 42 + i] != i * 3 + 1) ok = 0;
        check(ok, "echo reply payload");
    end

    // ---- mailbox: port A = 5000, datagram "hi!" from 6000
    spi_wr(16'h0600, 8'h13); spi_wr(16'h0601, 8'h88);
    eth(BMAC, 16'h0800);
    f16(34, 16'd6000); f16(36, 16'd5000); f16(38, 11); f16(40, 0); fr[42] = "h"; fr[43] = "i"; fr[44] = "!";
    ip(8'd17, 11, 6); inject;
    poll(16'h0604, 32'hFF00FFFF, 32'h01000003, 3000, ok);
    check(ok, "mailbox RX_FULL, length 3");
    spi_rd(16'h0608, w); check(w == PIP, "mailbox RX peer IP");
    spi_rd(16'h060C, w); check(w == {16'd6000, 16'd5000}, "mailbox RX ports");
    i = 0; while (!ev_cpu[1] && i < 5000) begin @(posedge clk); i = i + 1; end
    check(ev_cpu[1], "mailbox event level (raised after the window is written)");
    spi_pop(16'h1800, b0); spi_pop(16'h1800, b1); spi_pop(16'h1800, b2);
    check({b0, b1, b2} == "hi!", "mailbox payload via SPI pops");
    spi_wr(16'h0610, 8'h01);                                   // RX_DONE ...
    spi_rd(16'h0604, w); check(w[31:24] == 0, "RX_FULL hidden at once by the pending bit");
    check(!ev_cpu[1], "mailbox event masked while pending");
    repeat (60000) @(posedge clk);
    spi_rd(16'h0604, w); check(w[31:24] == 0, "RX_FULL cleared by the firmware");

    // ---- TCP: listen on HTTP, passive open from peer port 40000
    spi_wr(16'h0504, 8'h01);
    repeat (2000) @(posedge clk);
    seen = nfr;
    tcp_seg(16'd40000, 16'd80, 32'd1000, 32'd0, 8'h02, 0, 0);
    next_frame(400000, ok);
    check(ok && ip_valid(8'd6) && capm[fb + 47] == 8'h12 && c32(42) == 32'd1001, "SYN-ACK");
    iss = c32(38);
    tcp_seg(16'd40000, 16'd80, 32'd1001, iss + 1, 8'h10, 0, 0);
    poll(16'h0400, 32'hFF000000, 32'h03000000, 3000, ok);
    check(ok, "slot 0 ESTABLISHED in the window");
    spi_rd(16'h0404, w); check(w == {16'd512, 16'd0}, "TX_FREE 512 (hardware override)");
    tcp_seg(16'd40000, 16'd80, 32'd1001, iss + 1, 8'h18, 3, "GET");
    poll(16'h0400, 32'h0000FFFF, 32'd3, 3000, ok);
    check(ok, "RX_AVAIL 3 (hardware override)");
    check(ev_cpu[0], "TCP attention event");
    next_frame(400000, ok);
    check(ok && ip_valid(8'd6) && capm[fb + 47] == 8'h10 && c32(42) == 32'd1004, "ACK of 3 bytes");
    spi_pop(16'h1000, b0); spi_pop(16'h1000, b1); spi_pop(16'h1000, b2);
    check({b0, b1, b2} == "GET", "slot 0 data via SPI pops");
    spi_rd(16'h0400, w); check(w[15:0] == 0, "RX_AVAIL 0 after the pops");
    spi_wr(16'h1000, "O"); spi_wr(16'h1000, "K"); spi_wr(16'h1000, 8'h0A);
    spi_rd(16'h0404, w); check(w[31:16] == 16'd509, "TX_FREE 509 after 3 pushes");
    repeat (20000) @(posedge clk);
    check(nfr == seen, "nothing sent before TX_COMMIT");
    spi_wr(16'h0490, 8'h00);                                   // TX_COMMIT slot 0
    next_frame(400000, ok);
    check(ok && ip_valid(8'd6) && fl == 57 && c32(38) == iss + 1 && capm[fb + 54] == "O" && capm[fb + 55] == "K" &&
          capm[fb + 56] == 8'h0A, "data segment 'OK\\n' after TX_COMMIT");
    spi_wr(16'h0491, 8'h01);                                   // CMD: slot 0 CLOSE ...
    spi_rd(16'h0490, w); check(w[8], "CMD_BUSY pending bit set at once");
    next_frame(400000, ok);
    check(ok && ip_valid(8'd6) && (capm[fb + 47] & 8'h01) && c32(38) == iss + 4, "FIN after the data");
    spi_rd(16'h0490, w); check(!w[8], "CMD_BUSY clear after the firmware ran the command");
    tcp_seg(16'd40000, 16'd80, 32'd1004, iss + 5, 8'h11, 0, 0);
    poll(16'h0400, 32'hFF000000, 32'h09000000, 3000, ok);
    check(ok, "TIME_WAIT after the peer FIN");

    check(cpu_restarts == 0, "no CPU trap or restart");
    check(!rx_drop, "no RX ring drop");
    $display("%0d checks, %0d failed -> %0s", checks, fails, fails ? "FAIL" : "PASS");
    $finish;
end

initial begin #400000000; $display("TIMEOUT"); $display("%0d checks, %0d failed -> FAIL", checks, fails + 1); $finish; end
endmodule
