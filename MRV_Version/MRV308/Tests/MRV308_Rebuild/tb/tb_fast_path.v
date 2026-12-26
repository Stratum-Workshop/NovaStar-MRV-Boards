// Directed testbench for rtl/fast_path.v. Verilog-2001, written for Icarus Verilog.
//
// STATUS: written offline 2026-12-03; 2026-12-04 PASS (342 checks) in Icarus Verilog 13.0.
//
// Clocks: core 62.5 MHz; rx_clk 125.000 MHz; tx_clk 125.0625 MHz (+500 ppm), so every
// clock-domain crossing is exercised with genuinely asynchronous clocks.
//
// Infrastructure
//   * frame builders: Ethernet + IPv4 + TCP/UDP with correct (or corrupted) checksums
//   * RX driver: one byte per rx_clk like the MAC, >= 24 idle cycles between frames
//   * forward checker: every frame the fast path must pass to the slow path is queued
//     and compared byte-for-byte with what appears on m_rx_*; anything unexpected fails
//   * TX capture: parses and verifies every frame on m_tx_* (IP/TCP checksums, MACs,
//     lengths, zero payload, iperf3 UDP header); random tready backpressure
//   * slow-path injector: frames with ethertype 0x88B5 and a byte pattern, to check the
//     arbiter never interleaves or corrupts them
//   * TCP peer model for source mode, with deliberate segment loss
//
// Scenarios
//   P  disabled: everything passes through unchanged, nothing is generated
//   T1 TCP sink: in-order data, ACK numbers, out-of-order dup ACK, bad checksum, FIN and
//      foreign ports forwarded, stop, final counters
//   T2 TCP source: window-limited sending, loss -> 3 dup ACKs -> go-back-N, slow frames
//      interleaved by the arbiter, stop -> drain -> everything acknowledged
//   T3 TCP source with a one-segment window: loss recovered by RTO only
//   U1 UDP sink: iperf3 loss/out-of-order accounting, jitter steady and after a 40 us
//      delay, bad and zero UDP checksums
//   U2 UDP source: datagram format (64-bit pcount), rate 100 Mbit/s, stop
//   R  peer RST stops the path; re-arm shows no stale ACK or stale RST; 100 us delayed
//      ACK for a single segment; link-down stop
`timescale 1ns/1ps
module tb_fast_path;

// ------------------------------------------------------------------ clocks / resets
reg core_clk = 0, rx_clk = 0, tx_clk = 0;
always #8.000 core_clk = ~core_clk;
always #4.000 rx_clk   = ~rx_clk;
always #3.998 tx_clk   = ~tx_clk;
reg core_rst = 1, rx_rst = 1, tx_rst = 1;
integer rxc = 0, txc = 0;
always @(posedge rx_clk) rxc = rxc + 1;
always @(posedge tx_clk) txc = txc + 1;

localparam [47:0] LMAC = 48'h024D52560308, PMAC = 48'h001122334455;
localparam [31:0] LIP = 32'hC0A8013C, PIP = 32'hC0A80120;
localparam [15:0] LPORT = 16'd5201, PPORT = 16'd50000;
localparam [7:0]  FIN = 8'h01, SYN = 8'h02, RST = 8'h04, PSH = 8'h08, ACK = 8'h10;
localparam integer MSS = 1460;

// ------------------------------------------------------------------ DUT
reg         cfg_enable = 0, cfg_stop = 0, link_up = 1;
reg  [2:0]  cfg_mode = 0;
reg  [31:0] cfg_snd_nxt = 0, cfg_rcv_nxt = 0, cfg_max_ms = 0, cfg_udp_sec0 = 0;
reg  [15:0] cfg_mss = MSS, cfg_peer_wnd = 16'd512, cfg_udp_len = 16'd1400;
reg  [3:0]  cfg_peer_ws = 4'd7;
reg         cfg_our_ws = 1, cfg_pcount64 = 0;
reg  [16:0] cfg_rate_q16 = 0;
reg  [23:0] cfg_win_cap = 24'd262144;
// status: the statistics-bank views (2026-12-05 #2), named as the former st_* outputs
reg  [3:0]  st_rx_addr = 0, st_tx_addr = 0;
wire [39:0] st_rx_word, st_tx_word;
wire        st_stopped;
wire [39:0] rv0 = dut.rx_bank.view[0],  rv1 = dut.rx_bank.view[1],  rv2 = dut.rx_bank.view[2];
wire [39:0] rv3 = dut.rx_bank.view[3],  rv4 = dut.rx_bank.view[4],  rv5 = dut.rx_bank.view[5];
wire [39:0] rv6 = dut.rx_bank.view[6],  rv7 = dut.rx_bank.view[7],  rv8 = dut.rx_bank.view[8];
wire [39:0] rv9 = dut.rx_bank.view[9],  rv10 = dut.rx_bank.view[10], rv11 = dut.rx_bank.view[11];
wire [39:0] rv12 = dut.rx_bank.view[12], rv13 = dut.rx_bank.view[13];
wire [39:0] tv0 = dut.tx_bank.view[0],  tv1 = dut.tx_bank.view[1],  tv2 = dut.tx_bank.view[2];
wire [39:0] tv3 = dut.tx_bank.view[3],  tv4 = dut.tx_bank.view[4],  tv5 = dut.tx_bank.view[5];
wire [39:0] tv6 = dut.tx_bank.view[6],  tv7 = dut.tx_bank.view[7],  tv8 = dut.tx_bank.view[8];
wire [39:0] tv9 = dut.tx_bank.view[9],  tv10 = dut.tx_bank.view[10];
wire [2:0]  st_state = tv8[26:24], st_stop_reason = tv8[18:16];
wire [31:0] st_snd_una = tv9[31:0], st_snd_max = tv10[31:0], st_rcv_nxt = rv11[31:0];
wire [39:0] st_tx_payload = tv5, st_rx_payload = rv5;
wire [31:0] st_tx_frames = tv0[31:0], st_retx_segs = tv1[31:0], st_fast_retx = tv2[31:0];
wire [31:0] st_rto_events = tv3[31:0], st_tx_busy_cycles = tv4[31:0];
wire [31:0] st_rx_frames = rv0[31:0], st_rx_ooo = rv1[31:0], st_rx_bad = rv2[31:0];
wire [31:0] st_udp_packets = rv3[31:0], st_udp_lost = rv12[31:0], st_udp_ooo = rv4[31:0];
wire [31:0] st_jitter_q16 = rv13[31:0];
wire [31:0] st_mrx_frames = rv6[31:0], st_mrx_bytes = rv7[31:0], st_mtx_frames = tv6[31:0], st_mtx_bytes = tv7[31:0];
reg         mac_fcs = 0, mac_err = 0, mac_drop = 0;
integer     mrx_n = 0, mrx_b = 0, mtx_n = 0, mtx_b = 0;       // what the MAC counters must show
reg  [7:0]  s_rx_tdata = 0; reg s_rx_tvalid = 0, s_rx_tlast = 0, s_rx_tuser = 0;
wire [7:0]  m_rx_tdata; wire m_rx_tvalid, m_rx_tlast, m_rx_tuser;
reg  [7:0]  s_slow_tdata = 0; reg s_slow_tvalid = 0, s_slow_tlast = 0;
wire        s_slow_tready;
wire [7:0]  m_tx_tdata; wire m_tx_tvalid, m_tx_tlast, m_tx_tuser;
reg         m_tx_tready = 1;

fast_path #(.RTO_MIN_US(32'd200), .RTO_MAX_US(32'd5000), .DRAIN_MAX_US(32'd20000)) dut (
    .core_clk(core_clk), .core_rst(core_rst),
    .cfg_enable(cfg_enable), .cfg_stop(cfg_stop), .cfg_mode(cfg_mode),
    .cfg_local_mac(LMAC), .cfg_peer_mac(PMAC), .cfg_local_ip(LIP), .cfg_peer_ip(PIP),
    .cfg_local_port(LPORT), .cfg_peer_port(PPORT), .cfg_snd_nxt(cfg_snd_nxt), .cfg_rcv_nxt(cfg_rcv_nxt),
    .cfg_mss(cfg_mss), .cfg_peer_ws(cfg_peer_ws), .cfg_our_ws(cfg_our_ws), .cfg_peer_wnd(cfg_peer_wnd),
    .cfg_udp_len(cfg_udp_len), .cfg_rate_q16(cfg_rate_q16), .cfg_win_cap(cfg_win_cap),
    .cfg_pcount64(cfg_pcount64), .cfg_max_ms(cfg_max_ms), .cfg_udp_sec0(cfg_udp_sec0), .link_up(link_up), .st_refresh(1'b1),
    .st_rx_addr(st_rx_addr), .st_tx_addr(st_tx_addr), .st_rx_word(st_rx_word), .st_tx_word(st_tx_word),
    .st_stopped(st_stopped), .mac_rx_bad_fcs(mac_fcs), .mac_rx_bad_frame(mac_err), .mac_rx_drop(mac_drop),
    .rx_clk(rx_clk), .rx_rst(rx_rst),
    .s_rx_tdata(s_rx_tdata), .s_rx_tvalid(s_rx_tvalid), .s_rx_tlast(s_rx_tlast), .s_rx_tuser(s_rx_tuser),
    .m_rx_tdata(m_rx_tdata), .m_rx_tvalid(m_rx_tvalid), .m_rx_tlast(m_rx_tlast), .m_rx_tuser(m_rx_tuser),
    .tx_clk(tx_clk), .tx_rst(tx_rst),
    .s_slow_tdata(s_slow_tdata), .s_slow_tvalid(s_slow_tvalid), .s_slow_tlast(s_slow_tlast),
    .s_slow_tuser(1'b0), .s_slow_tready(s_slow_tready),
    .m_tx_tdata(m_tx_tdata), .m_tx_tvalid(m_tx_tvalid), .m_tx_tlast(m_tx_tlast), .m_tx_tuser(m_tx_tuser),
    .m_tx_tready(m_tx_tready)
);

// ------------------------------------------------------------------ bookkeeping
integer errors = 0, checks = 0;
task chk;
    input cond; input [8*72-1:0] msg;
    begin
        checks = checks + 1;
        if (!cond) begin errors = errors + 1; $display("  FAIL @%0t: %0s", $time, msg); end
    end
endtask
task chk_eq;
    input [39:0] got, exp; input [8*48-1:0] what;
    begin
        checks = checks + 1;
        if (got !== exp) begin
            errors = errors + 1;
            $display("  FAIL @%0t: %0s = %0d (0x%0h), expected %0d (0x%0h)", $time, what, got, got, exp, exp);
        end
    end
endtask

// ------------------------------------------------------------------ frame builder
reg [7:0]  rf [0:2047];
integer    rf_n = 0;
reg [15:0] ipid = 16'h1000;

function [15:0] ocsum;                     // ones-complement sum (folded) of rf[start..start+n-1]
    input integer start, n; input [31:0] init;
    integer q; reg [31:0] s;
    begin
        s = init;
        for (q = 0; q < n; q = q + 2)
            s = s + {rf[start+q], (q + 1 < n) ? rf[start+q+1] : 8'h00};
        s = {16'd0, s[15:0]} + {16'd0, s[31:16]};
        s = {16'd0, s[15:0]} + {16'd0, s[31:16]};
        ocsum = s[15:0];
    end
endfunction

task put16; input integer o; input [15:0] v; begin rf[o] = v[15:8]; rf[o+1] = v[7:0]; end endtask
task put32; input integer o; input [31:0] v; begin put16(o, v[31:16]); put16(o + 2, v[15:0]); end endtask

task build_ip;                              // Ethernet + IPv4 header for an L4 length
    input [7:0] proto; input integer l4len;
    begin
        put16(0, LMAC[47:32]); put32(2, LMAC[31:0]);
        put16(6, PMAC[47:32]); put32(8, PMAC[31:0]);
        put16(12, 16'h0800);
        rf[14] = 8'h45; rf[15] = 8'h00; put16(16, 20 + l4len); put16(18, ipid); ipid = ipid + 1;
        rf[20] = 8'h40; rf[21] = 8'h00; rf[22] = 8'd64; rf[23] = proto; put16(24, 16'h0000);
        put32(26, PIP); put32(30, LIP);
        put16(24, ~ocsum(14, 20, 0));
    end
endtask

task pad_frame;                             // Ethernet minimum (FCS is the MAC's business)
    integer q;
    begin for (q = rf_n; q < 60; q = q + 1) rf[q] = 8'h00; if (rf_n < 60) rf_n = 60; end
endtask

task build_tcp;
    input [15:0] sp, dp; input [31:0] seq, ack; input [7:0] fl; input [15:0] wnd;
    input integer plen; input corrupt;
    integer q; reg [31:0] ps; reg [15:0] c;
    begin
        build_ip(8'd6, 20 + plen);
        put16(34, sp); put16(36, dp); put32(38, seq); put32(42, ack);
        rf[46] = 8'h50; rf[47] = fl; put16(48, wnd); put16(50, 16'h0000); put16(52, 16'h0000);
        for (q = 0; q < plen; q = q + 1) rf[54 + q] = q * 7 + seq[7:0];
        ps = PIP[31:16] + PIP[15:0] + LIP[31:16] + LIP[15:0] + 6 + 20 + plen;
        c = ~ocsum(34, 20 + plen, ps);
        put16(50, corrupt ? (c ^ 16'h0101) : c);
        rf_n = 54 + plen; pad_frame;
    end
endtask

task build_udp;
    input [15:0] sp, dp; input integer plen; input [31:0] sec, usec, pc;
    input pc64; input zero_csum; input corrupt;
    integer q, h; reg [31:0] ps; reg [15:0] c;
    begin
        build_ip(8'd17, 8 + plen);
        put16(34, sp); put16(36, dp); put16(38, 8 + plen); put16(40, 16'h0000);
        put32(42, sec); put32(46, usec);
        if (pc64) begin put32(50, 0); put32(54, pc); h = 16; end else begin put32(50, pc); h = 12; end
        for (q = h; q < plen; q = q + 1) rf[42 + q] = q[7:0] ^ 8'h3C;
        ps = PIP[31:16] + PIP[15:0] + LIP[31:16] + LIP[15:0] + 17 + 8 + plen;
        c = ~ocsum(34, 8 + plen, ps);
        if (c == 16'h0000) c = 16'hFFFF;
        if (zero_csum) c = 16'h0000;
        put16(40, corrupt ? (c ^ 16'h0101) : c);
        rf_n = 42 + plen; pad_frame;
    end
endtask

task build_arp;                             // a non-IP frame
    integer q;
    begin
        put16(0, 16'hFFFF); put32(2, 32'hFFFFFFFF); put16(6, PMAC[47:32]); put32(8, PMAC[31:0]);
        put16(12, 16'h0806);
        for (q = 14; q < 60; q = q + 1) rf[q] = q[7:0];
        rf_n = 60;
    end
endtask

// ------------------------------------------------------------------ RX driver + forward checker
localparam EXPQ = 16;
reg [7:0] exp_buf [0:EXPQ*2048-1];
integer   exp_len [0:EXPQ-1];
integer   exp_w = 0, exp_r = 0, fwd_n = 0;

task rx_send;                               // send rf[0..rf_n-1]; exp_fwd: must reach the slow path
    input exp_fwd;
    integer q;
    begin
        if (exp_fwd) begin
            for (q = 0; q < rf_n; q = q + 1) exp_buf[(exp_w % EXPQ) * 2048 + q] = rf[q];
            exp_len[exp_w % EXPQ] = rf_n; exp_w = exp_w + 1;
        end
        for (q = 0; q < rf_n; q = q + 1) begin
            @(negedge rx_clk);
            s_rx_tdata = rf[q]; s_rx_tvalid = 1; s_rx_tlast = (q == rf_n - 1); s_rx_tuser = 0;
        end
        @(negedge rx_clk); s_rx_tvalid = 0; s_rx_tlast = 0;
        mrx_n = mrx_n + 1; mrx_b = mrx_b + rf_n + 4;
        repeat (24) @(negedge rx_clk);      // inter-frame gap + preamble
    end
endtask

task rx_wait_until;                         // idle until rx cycle counter reaches t
    input integer t;
    begin while (rxc < t) @(negedge rx_clk); end
endtask

reg [7:0] fbuf [0:2047];
integer   fb_n = 0, fq;
reg       fb_bad;
always @(posedge rx_clk) begin
    if (m_rx_tvalid) begin
        fbuf[fb_n] = m_rx_tdata; fb_n = fb_n + 1;
        if (m_rx_tlast) begin
            fwd_n = fwd_n + 1; checks = checks + 1;
            if (exp_r >= exp_w) begin
                errors = errors + 1;
                $display("  FAIL @%0t: unexpected frame forwarded to the slow path (%0d bytes, type %02h%02h)",
                         $time, fb_n, fbuf[12], fbuf[13]);
            end else begin
                fb_bad = (fb_n != exp_len[exp_r % EXPQ]);
                for (fq = 0; fq < fb_n && !fb_bad; fq = fq + 1)
                    if (fbuf[fq] != exp_buf[(exp_r % EXPQ) * 2048 + fq]) fb_bad = 1;
                if (fb_bad) begin
                    errors = errors + 1;
                    $display("  FAIL @%0t: forwarded frame %0d differs from what was sent", $time, exp_r);
                end
                exp_r = exp_r + 1;
            end
            fb_n = 0;
        end
    end
end

task expect_forwarded_all;                  // all queued pass-through frames have arrived
    begin
        repeat (200) @(negedge rx_clk);
        chk(exp_r == exp_w, "all expected pass-through frames reached the slow path");
        exp_r = exp_w;
    end
endtask

// ------------------------------------------------------------------ TX capture
localparam MAXT = 1024;
reg [1:0]  t_kind  [0:MAXT-1];             // 0 TCP, 1 UDP, 2 slow (88B5), 3 other
reg        t_ok    [0:MAXT-1];
reg [31:0] t_seq   [0:MAXT-1];
reg [31:0] t_ack   [0:MAXT-1];
reg [7:0]  t_flags [0:MAXT-1];
reg [15:0] t_wnd   [0:MAXT-1];
reg [15:0] t_plen  [0:MAXT-1];
reg [31:0] t_sec   [0:MAXT-1];
reg [31:0] t_usec  [0:MAXT-1];
reg [31:0] t_pc    [0:MAXT-1];
reg [31:0] t_pchi  [0:MAXT-1];
reg [7:0]  t_mark  [0:MAXT-1];
integer    t_time  [0:MAXT-1];
integer    tcap_n = 0, trd = 0;

reg [7:0]  tcb [0:2047];
integer    tcb_n = 0;

function [15:0] ocsum_c;
    input integer start, n; input [31:0] init;
    integer q; reg [31:0] s;
    begin
        s = init;
        for (q = 0; q < n; q = q + 2)
            s = s + {tcb[start+q], (q + 1 < n) ? tcb[start+q+1] : 8'h00};
        s = {16'd0, s[15:0]} + {16'd0, s[31:16]};
        s = {16'd0, s[15:0]} + {16'd0, s[31:16]};
        ocsum_c = s[15:0];
    end
endfunction

task parse_tx;
    integer q; reg ok; reg [15:0] iplen, l4len;
    begin
        t_time[tcap_n] = txc; ok = 1;
        t_seq[tcap_n] = 0; t_ack[tcap_n] = 0; t_flags[tcap_n] = 0; t_plen[tcap_n] = 0;
        if ({tcb[12], tcb[13]} == 16'h88B5) begin
            t_kind[tcap_n] = 2; t_mark[tcap_n] = tcb[14];
            for (q = 15; q < tcb_n; q = q + 1) if (tcb[q] != tcb[14] + q[7:0]) ok = 0;
        end else if ({tcb[12], tcb[13]} == 16'h0800) begin
            iplen = {tcb[16], tcb[17]}; l4len = iplen - 16'd20;
            if ({tcb[0], tcb[1], tcb[2], tcb[3], tcb[4], tcb[5]} != PMAC) ok = 0;
            if ({tcb[6], tcb[7], tcb[8], tcb[9], tcb[10], tcb[11]} != LMAC) ok = 0;
            if (tcb[14] != 8'h45 || ocsum_c(14, 20, 0) != 16'hFFFF) ok = 0;
            if ({tcb[26], tcb[27], tcb[28], tcb[29]} != LIP || {tcb[30], tcb[31], tcb[32], tcb[33]} != PIP) ok = 0;
            if ({tcb[34], tcb[35]} != LPORT || {tcb[36], tcb[37]} != PPORT) ok = 0;
            if (tcb_n != 14 + iplen) ok = 0;                    // generator output is unpadded
            if (tcb[23] == 8'd6) begin
                t_kind[tcap_n] = 0;
                t_seq[tcap_n] = {tcb[38], tcb[39], tcb[40], tcb[41]};
                t_ack[tcap_n] = {tcb[42], tcb[43], tcb[44], tcb[45]};
                t_flags[tcap_n] = tcb[47]; t_wnd[tcap_n] = {tcb[48], tcb[49]};
                t_plen[tcap_n] = l4len - 16'd20;
                if (tcb[46] != 8'h50) ok = 0;
                if (ocsum_c(34, l4len, LIP[31:16] + LIP[15:0] + PIP[31:16] + PIP[15:0] + 6 + l4len) != 16'hFFFF) ok = 0;
                for (q = 54; q < tcb_n; q = q + 1) if (tcb[q] != 0) ok = 0;
            end else if (tcb[23] == 8'd17) begin
                t_kind[tcap_n] = 1;
                t_plen[tcap_n] = {tcb[38], tcb[39]} - 16'd8;
                if ({tcb[38], tcb[39]} != l4len || {tcb[40], tcb[41]} != 16'h0000) ok = 0;
                t_sec[tcap_n]  = {tcb[42], tcb[43], tcb[44], tcb[45]};
                t_usec[tcap_n] = {tcb[46], tcb[47], tcb[48], tcb[49]};
                t_pchi[tcap_n] = {tcb[50], tcb[51], tcb[52], tcb[53]};
                t_pc[tcap_n]   = {tcb[54], tcb[55], tcb[56], tcb[57]};
            end else t_kind[tcap_n] = 3;
        end else t_kind[tcap_n] = 3;
        t_ok[tcap_n] = ok;
        if (!ok) $display("  [tx %0d] malformed frame (%0d bytes)", tcap_n, tcb_n);
        tcap_n = tcap_n + 1;
    end
endtask

always @(posedge tx_clk) begin
    if (m_tx_tvalid && m_tx_tready) begin
        tcb[tcb_n] = m_tx_tdata; tcb_n = tcb_n + 1;
        if (m_tx_tlast) begin
            mtx_n = mtx_n + 1; mtx_b = mtx_b + ((tcb_n < 60) ? 64 : tcb_n + 4);
            parse_tx; tcb_n = 0;
        end
    end
end

reg [15:0] bp = 16'hACE1;
always @(posedge tx_clk) begin                // MAC-like tready with occasional stalls; changed
    #1;                                       // 1 ns after the edge so it is stable at negedge
    bp = {bp[14:0], bp[15] ^ bp[13] ^ bp[12] ^ bp[10]};
    m_tx_tready = (bp[2:0] != 3'b000);
end

integer ti;                                  // index of the frame returned by next_tx
task next_tx;                                // wait for the next captured frame
    input integer timeout_cycles;
    integer t;
    begin
        t = 0;
        while (tcap_n <= trd && t < timeout_cycles) begin @(negedge tx_clk); t = t + 1; end
        if (tcap_n <= trd) ti = -1;
        else begin ti = trd; trd = trd + 1; end
    end
endtask

task expect_no_tx;
    input integer cycles; input [8*40-1:0] what;
    begin
        repeat (cycles) @(negedge tx_clk);
        checks = checks + 1;
        if (tcap_n != trd) begin
            errors = errors + 1;
            $display("  FAIL @%0t: %0d unexpected TX frame(s) during '%0s'", $time, tcap_n - trd, what);
            trd = tcap_n;
        end
    end
endtask

// ------------------------------------------------------------------ slow-path injector
reg       slow_req = 0;
reg [7:0] slow_mark = 0;
integer   slow_len = 200, slow_sent = 0;
always @(negedge tx_clk) begin : slow_inj
    integer q;
    reg [7:0] mk;
    if (slow_req) begin
        slow_req = 0;
        mk = slow_mark;                       // latched: a new request may change slow_mark
        for (q = 0; q < slow_len; q = q + 1) begin
            s_slow_tvalid = 1; s_slow_tlast = (q == slow_len - 1);
            if (q < 6) s_slow_tdata = 8'hFF;
            else if (q < 12) s_slow_tdata = 8'h00;
            else if (q == 12) s_slow_tdata = 8'h88;
            else if (q == 13) s_slow_tdata = 8'hB5;
            else if (q == 14) s_slow_tdata = mk;
            else s_slow_tdata = mk + q[7:0];
            // tready is combinational and stable at negedge: if it is high now, the byte
            // transfers at the next rising edge
            while (!s_slow_tready) @(negedge tx_clk);
            @(negedge tx_clk);
        end
        s_slow_tvalid = 0; s_slow_tlast = 0;
        slow_sent = slow_sent + 1;
    end
end

// ------------------------------------------------------------------ control helpers
task core_cycles; input integer n; begin repeat (n) @(negedge core_clk); end endtask
task do_stop; begin @(negedge core_clk); cfg_stop = 1; @(negedge core_clk); cfg_stop = 0; end endtask
task arm;
    input [2:0] mode;
    begin
        @(negedge core_clk); cfg_mode = mode;
        core_cycles(4); cfg_enable = 1;
        core_cycles(40);
        chk_eq(st_state, 1, "state RUNNING after enable");
    end
endtask
task disarm; begin @(negedge core_clk); cfg_enable = 0; core_cycles(40); end endtask
task wait_state;
    input [2:0] s; input integer max_core_cycles;
    integer t;
    begin
        t = 0;
        while (st_state != s && t < max_core_cycles) begin @(negedge core_clk); t = t + 1; end
        chk_eq(st_state, s, "fast-path state");
    end
endtask

// ------------------------------------------------------------------ scenarios
reg  [31:0] R0, S0, peer_rcv, last_ack_seen, base_rx, j0, tx_hi;
integer i, n_ack, n_data, n_slow, dropped, u2_first, n_udp_all, retx_seen, first_t, last_t, n_udp, gap_min, gap_max;
reg  drop_done, stop_sent;

initial begin
    repeat (20) @(negedge core_clk);
    core_rst = 0; rx_rst = 0; tx_rst = 0;
    repeat (20) @(negedge core_clk);

    // ============================================================== P. pass-through when disabled
    $display("P. disabled: pass-through and silence");
    build_tcp(PPORT, LPORT, 32'h100, 32'h200, ACK | PSH, 16'd512, 100, 0); rx_send(1);
    build_udp(PPORT, LPORT, 200, 1, 2, 3, 0, 0, 0);                         rx_send(1);
    build_arp;                                                               rx_send(1);
    expect_forwarded_all;
    expect_no_tx(2000, "disabled");

    // ============================================================== T1. TCP sink
    $display("T1. TCP sink");
    R0 = 32'h2000_0000; S0 = 32'h1000_0000;
    cfg_rcv_nxt = R0; cfg_snd_nxt = S0; cfg_our_ws = 1;
    arm(3'd1);
    n_ack = 0; last_ack_seen = R0;
    for (i = 0; i < 10; i = i + 1) begin
        build_tcp(PPORT, LPORT, R0 + i * MSS, S0, ACK | PSH, 16'd512, MSS, 0);
        rx_send(0);
    end
    // collect ACKs until the cumulative ACK covers all 10 segments
    ti = 0;
    while (ti >= 0 && last_ack_seen != R0 + 10 * MSS) begin
        next_tx(40000);
        if (ti >= 0) begin
            chk(t_ok[ti] && t_kind[ti] == 0, "T1: ACK frame well formed");
            chk_eq(t_flags[ti], ACK, "T1: ACK flags");
            chk_eq(t_seq[ti], S0, "T1: ACK seq = our SND.NXT");
            chk_eq(t_wnd[ti], 32768, "T1: advertised window (4 MiB >> 7)");
            chk(t_plen[ti] == 0, "T1: ACK has no payload");
            chk(!(t_ack[ti] - R0 > 10 * MSS), "T1: never ACKs data not received");
            chk((t_ack[ti] - R0) % MSS == 0, "T1: ACK on a segment boundary");
            last_ack_seen = t_ack[ti]; n_ack = n_ack + 1;
        end
    end
    chk_eq(last_ack_seen, R0 + 10 * MSS, "T1: cumulative ACK after 10 segments");
    chk(n_ack >= 1 && n_ack <= 10, "T1: ACK count within 1..10 (every 2nd segment, coalescing allowed)");
    // out of order: segment 12 while 11 is expected -> immediate duplicate ACK
    build_tcp(PPORT, LPORT, R0 + 11 * MSS, S0, ACK | PSH, 16'd512, MSS, 0); rx_send(0);
    next_tx(40000);
    chk(ti >= 0, "T1: duplicate ACK sent");
    if (ti >= 0) chk_eq(t_ack[ti], R0 + 10 * MSS, "T1: dup ACK repeats RCV.NXT");
    // corrupted in-order segment: dropped, no ACK change
    build_tcp(PPORT, LPORT, R0 + 10 * MSS, S0, ACK | PSH, 16'd512, MSS, 1); rx_send(0);
    // FIN from the peer and a different source port: both must reach the slow path
    build_tcp(PPORT, LPORT, R0 + 10 * MSS, S0, ACK | FIN, 16'd512, 0, 0); rx_send(1);
    build_tcp(PPORT + 16'd1, LPORT, 32'h5, 32'h6, ACK, 16'd512, 10, 0); rx_send(1);
    expect_forwarded_all;
    expect_no_tx(30000, "after bad checksum / FIN (no new data)");
    do_stop;
    wait_state(3'd3, 2000);
    core_cycles(100);
    chk_eq(st_stop_reason, 1, "T1: stop reason HOST");
    chk_eq(st_rcv_nxt, R0 + 10 * MSS, "T1: RCV.NXT");
    chk_eq(st_rx_payload, 10 * MSS, "T1: accepted payload bytes");
    chk_eq(st_rx_frames, 12, "T1: diverted frames (10 + out-of-order + corrupted)");
    chk_eq(st_rx_ooo, 1, "T1: out-of-order count");
    chk_eq(st_rx_bad, 1, "T1: bad-frame count");
    disarm;
    chk_eq(st_state, 0, "T1: idle after disable");

    // ============================================================== T2. TCP source, loss -> go-back-N
    $display("T2. TCP source: window cap 8 segments, one loss, slow frames interleaved, drain");
    S0 = 32'h3000_0000; R0 = 32'h4000_0000;
    cfg_snd_nxt = S0; cfg_rcv_nxt = R0; cfg_peer_wnd = 16'd512; cfg_peer_ws = 4'd7;   // 64 KiB
    cfg_win_cap = 8 * MSS; cfg_mss = MSS;
    trd = tcap_n;
    arm(3'd2);
    peer_rcv = S0; n_data = 0; n_slow = 0; dropped = 0; drop_done = 0; retx_seen = 0;
    tx_hi = S0; stop_sent = 0;
    ti = 0;
    while (ti >= 0 && st_state != 3'd3) begin
        next_tx(60000);
        if (ti >= 0) begin
            chk(t_ok[ti], "T2: frame well formed");
            if (t_kind[ti] == 2) n_slow = n_slow + 1;
            else if (t_kind[ti] == 0) begin
                n_data = n_data + 1;
                chk_eq(t_plen[ti], MSS, "T2: full-size segment");
                chk_eq(t_ack[ti], R0, "T2: ACK field = our RCV.NXT");
                chk(((t_seq[ti] - S0) % MSS) == 0, "T2: segment on an MSS boundary");
                chk(!((t_seq[ti] + MSS - peer_rcv > 8 * MSS) && (t_seq[ti] + MSS - peer_rcv < 32'h8000_0000)),
                    "T2: in-flight never exceeds the window cap");
                // retransmission = a sequence number below the highest end ever sent
                if (t_seq[ti] - S0 < tx_hi - S0) retx_seen = retx_seen + 1;
                else tx_hi = t_seq[ti] + MSS;
                if (n_data == 5 && !drop_done) begin
                    drop_done = 1; dropped = t_seq[ti];          // lose this one
                end else if (t_seq[ti] == peer_rcv) begin
                    peer_rcv = peer_rcv + MSS;
                end
                // ACK every segment (duplicate ACKs while the hole is open)
                build_tcp(PPORT, LPORT, R0, peer_rcv, ACK, 16'd512, 0, 0); rx_send(0);
                if (n_data == 12) begin slow_mark = 8'h40; slow_req = 1; end
                if (n_data == 13) begin slow_mark = 8'h80; slow_req = 1; end
                if (peer_rcv - S0 >= 30 * MSS && !stop_sent) begin do_stop; stop_sent = 1; end
            end
        end
    end
    chk(st_state == 3'd3, "T2: reached STOPPED");
    core_cycles(100);
    chk_eq(st_stop_reason, 1, "T2: stop reason HOST");
    chk(drop_done, "T2: a segment was dropped");
    chk(st_fast_retx >= 1, "T2: fast retransmit (3 duplicate ACKs) happened");
    chk(st_retx_segs >= 1 && retx_seen >= 1, "T2: retransmitted segments seen and counted");
    chk(n_slow == 2, "T2: both slow-path frames went out intact between fast frames");
    chk_eq(st_snd_una, st_snd_max, "T2: drained: everything acknowledged");
    chk_eq(peer_rcv, st_snd_max, "T2: peer received exactly up to SND.MAX");
    chk_eq(st_tx_payload, st_snd_max - S0, "T2: unique payload = SND.MAX - ISS");
    disarm;

    // ============================================================== T3. RTO with a one-segment window
    $display("T3. TCP source: single segment in flight, loss recovered only by RTO");
    S0 = 32'h5000_0000;
    cfg_snd_nxt = S0; cfg_win_cap = MSS;
    trd = tcap_n;
    arm(3'd2);
    next_tx(60000);
    chk(ti >= 0 && t_seq[ti] == S0, "T3: first segment");
    first_t = t_time[ti];                                   // not ACKed: lost
    next_tx(400 * 125);                                     // RTO_MIN = 200 us, plus frame time
    chk(ti >= 0 && t_seq[ti] == S0, "T3: same segment retransmitted after RTO");
    if (ti >= 0) chk(t_time[ti] - first_t >= 190 * 125, "T3: not before the RTO expired");
    core_cycles(100);
    chk(st_rto_events >= 1, "T3: RTO counted");
    build_tcp(PPORT, LPORT, R0, S0 + MSS, ACK, 16'd512, 0, 0); rx_send(0);
    next_tx(60000);
    chk(ti >= 0 && t_seq[ti] == S0 + MSS, "T3: next segment after the ACK");
    do_stop;
    build_tcp(PPORT, LPORT, R0, S0 + 2 * MSS, ACK, 16'd512, 0, 0); rx_send(0);
    wait_state(3'd3, 20000);
    core_cycles(100);
    chk_eq(st_snd_una, S0 + 2 * MSS, "T3: drained to the last ACK");
    disarm;
    trd = tcap_n;

    // ============================================================== U1. UDP sink
    $display("U1. UDP sink: loss / out-of-order like iperf3, jitter");
    cfg_pcount64 = 0;
    arm(3'd3);
    base_rx = rxc + 1000;
    // pcount sequence with arrival slots every 100 us; sent usec matches the slot
    for (i = 0; i < 9; i = i + 1) begin
        rx_wait_until(base_rx + i * 12500);
        case (i)
            0: build_udp(PPORT, LPORT, 1400, 7, i * 100, 1, 0, 0, 0);
            1: build_udp(PPORT, LPORT, 1400, 7, i * 100, 2, 0, 0, 0);
            2: build_udp(PPORT, LPORT, 1400, 7, i * 100, 3, 0, 0, 0);
            3: build_udp(PPORT, LPORT, 1400, 7, i * 100, 5, 0, 0, 0);
            4: build_udp(PPORT, LPORT, 1400, 7, i * 100, 6, 0, 0, 0);
            5: build_udp(PPORT, LPORT, 1400, 7, i * 100, 4, 0, 0, 0);
            6: build_udp(PPORT, LPORT, 1400, 7, i * 100, 7, 0, 0, 0);
            7: build_udp(PPORT, LPORT, 1400, 7, i * 100, 8, 0, 0, 0);
            default: build_udp(PPORT, LPORT, 1400, 7, i * 100, 11, 0, 0, 0);
        endcase
        rx_send(0);
    end
    core_cycles(200);
    chk_eq(st_udp_packets, 9, "U1: packets");
    chk_eq(st_udp_lost, 2, "U1: lost (gap 9,10; the late 4 cancelled one)");
    chk_eq(st_udp_ooo, 1, "U1: out-of-order");
    chk(st_jitter_q16 < 32'd65536, "U1: jitter < 1 us with steady spacing");
    j0 = st_jitter_q16;
    // one datagram 40 us late: |D| = 40 us -> J += (40 - J)/16 ~ 2.5 us
    rx_wait_until(base_rx + 9 * 12500 + 40 * 125);
    build_udp(PPORT, LPORT, 1400, 7, 900, 12, 0, 0, 0); rx_send(0);
    core_cycles(200);
    chk(st_jitter_q16 > 32'd2 * 65536 && st_jitter_q16 < 32'd3 * 65536 + 32768,
        "U1: jitter 2.0..3.5 us after a 40 us delay");
    // corrupted UDP checksum: bad, not counted; zero checksum: accepted
    build_udp(PPORT, LPORT, 1400, 7, 1000, 13, 0, 0, 1); rx_send(0);
    build_udp(PPORT, LPORT, 1400, 7, 1100, 13, 0, 1, 0); rx_send(0);
    core_cycles(200);
    chk_eq(st_rx_bad, 1, "U1: bad UDP checksum counted");
    chk_eq(st_udp_packets, 11, "U1: zero-checksum datagram accepted");
    chk_eq(st_rx_payload, 11 * 1400, "U1: payload bytes");
    // odd payload length: the trailing byte is the high half of the last checksum word
    // (2026-12-05, byte-wise checksum in fast_path); a corrupted odd datagram is still bad
    build_udp(PPORT, LPORT, 1401, 7, 1200, 14, 0, 0, 0); rx_send(0);
    build_udp(PPORT, LPORT, 1401, 7, 1300, 15, 0, 0, 1); rx_send(0);
    core_cycles(200);
    chk_eq(st_udp_packets, 12, "U1: odd-length datagram accepted");
    chk_eq(st_rx_bad, 2, "U1: corrupted odd-length datagram counted bad");
    chk_eq(st_rx_payload, 11 * 1400 + 1401, "U1: payload bytes with the odd datagram");
    expect_no_tx(2000, "UDP sink generates nothing");
    do_stop;
    wait_state(3'd3, 2000);
    disarm;

    // ============================================================== U2. UDP source
    $display("U2. UDP source: 1400-byte datagrams, 64-bit pcount, 100 Mbit/s");
    cfg_udp_len = 16'd1400; cfg_pcount64 = 1; cfg_udp_sec0 = 32'd1000;
    cfg_rate_q16 = 17'd6554;                                 // 100e6 * 65536 / 1e9
    trd = tcap_n; u2_first = tcap_n;
    arm(3'd4);
    n_udp = 0; n_slow = 0; gap_min = 32'h7FFFFFFF; gap_max = 0; last_t = 0;
    while (n_udp < 12) begin
        next_tx(40000);
        if (ti < 0) n_udp = 99;
        else if (t_kind[ti] == 2) n_slow = n_slow + 1;
        else begin
            chk(t_ok[ti] && t_kind[ti] == 1, "U2: datagram well formed (checksum 0, lengths)");
            chk_eq(t_plen[ti], 1400, "U2: payload length");
            chk_eq(t_pchi[ti], 0, "U2: pcount high word");
            chk_eq(t_pc[ti], n_udp + 1, "U2: pcount sequence");
            chk_eq(t_sec[ti], 1000, "U2: seconds field");
            if (n_udp > 0) begin
                if (t_time[ti] - last_t < gap_min) gap_min = t_time[ti] - last_t;
                if (t_time[ti] - last_t > gap_max) gap_max = t_time[ti] - last_t;
            end
            last_t = t_time[ti]; n_udp = n_udp + 1;
            if (n_udp == 5) begin slow_mark = 8'hC0; slow_req = 1; end
        end
    end
    // 1400 B at 100 Mbit/s = 112 us = 14000 cycles at 125 MHz (+/- one frame of jitter
    // from tready stalls and the slow frame)
    chk(gap_min > 13000 && gap_max < 15500, "U2: datagram spacing matches 100 Mbit/s");
    chk(n_slow == 1, "U2: slow frame passed during UDP generation");
    do_stop;
    wait_state(3'd3, 2000);
    repeat (3000) @(negedge tx_clk);                         // a datagram already started may finish
    trd = tcap_n;
    expect_no_tx(30000, "after UDP stop");
    core_cycles(100);
    n_udp_all = 0;
    for (i = u2_first; i < tcap_n; i = i + 1) if (t_kind[i] == 1) n_udp_all = n_udp_all + 1;
    chk_eq(st_tx_payload, n_udp_all * 1400, "U2: payload counter = datagrams on the wire x 1400");
    disarm;
    cfg_rate_q16 = 0; cfg_pcount64 = 0;
    trd = tcap_n;

    // ============================================================== R. RST, re-arm, delayed ACK, link
    $display("R. peer RST stop, re-arm without stale state, delayed ACK, link down");
    R0 = 32'h6000_0000; cfg_rcv_nxt = R0; cfg_snd_nxt = 32'h7000_0000;
    arm(3'd1);
    build_tcp(PPORT, LPORT, R0, 32'h7000_0000, RST | ACK, 16'd0, 0, 0); rx_send(1);
    wait_state(3'd3, 4000);
    core_cycles(100);
    chk_eq(st_stop_reason, 4, "R: stop reason peer RST");
    expect_forwarded_all;
    disarm;
    R0 = 32'h6100_0000; cfg_rcv_nxt = R0;
    trd = tcap_n;
    arm(3'd1);
    expect_no_tx(500 * 125, "re-arm: no stale ACK within 500 us");
    chk_eq(st_state, 1, "R: still RUNNING after re-arm (old RST not replayed)");
    build_tcp(PPORT, LPORT, R0, 32'h7000_0000, ACK | PSH, 16'd512, MSS, 0); rx_send(0);
    next_tx(300 * 125);
    chk(ti >= 0, "R: single segment ACKed by the 100 us timer");
    if (ti >= 0) chk_eq(t_ack[ti], R0 + MSS, "R: delayed ACK number");
    link_up = 0;
    wait_state(3'd3, 2000);
    core_cycles(100);
    chk_eq(st_stop_reason, 3, "R: stop reason link down");
    chk(st_stopped == 1'b1, "R: st_stopped (core_clk) while STOPPED");
    link_up = 1;
    disarm;
    core_cycles(20);
    chk(st_stopped == 1'b0, "R: st_stopped clear after disarm");

    // ============================================================== statistics banks
    // MAC counters (never cleared by arm) count every frame of the whole run; error pulses
    $display("S. statistics banks: MAC counters, error events, view read ports");
    repeat (3) begin @(negedge rx_clk); mac_fcs = 1; @(negedge rx_clk); mac_fcs = 0; repeat (30) @(negedge rx_clk); end
    repeat (2) begin @(negedge rx_clk); mac_err = 1; @(negedge rx_clk); mac_err = 0; repeat (30) @(negedge rx_clk); end
    @(negedge rx_clk); mac_fcs = 1; mac_err = 1; @(negedge rx_clk); mac_fcs = 0; mac_err = 0;   // FCS wins
    repeat (30) @(negedge rx_clk);
    @(negedge rx_clk); mac_drop = 1; @(negedge rx_clk); mac_drop = 0;
    repeat (200) @(negedge core_clk);
    chk_eq(st_mrx_frames, mrx_n, "S: MAC RX frames");
    chk_eq(st_mrx_bytes, mrx_b, "S: MAC RX bytes (DA..FCS)");
    chk_eq(st_mtx_frames, mtx_n, "S: MAC TX frames");
    chk_eq(st_mtx_bytes, mtx_b, "S: MAC TX bytes (padded, with FCS)");
    chk_eq(rv8, 4, "S: MAC FCS errors");
    chk_eq(rv9, 2, "S: MAC other errors (FCS has priority)");
    chk_eq(rv10, 1, "S: RX ring drops");
    st_rx_addr = 4'd7; st_tx_addr = 4'd6; #1;
    chk_eq(st_rx_word, rv7, "S: RX view read port");
    chk_eq(st_tx_word, tv6, "S: TX view read port");
    st_rx_addr = 4'd11; st_tx_addr = 4'd8; #1;
    chk_eq(st_rx_word, rv11, "S: RX view read port (direct word)");
    chk_eq(st_tx_word, {13'd0, 3'd0, 5'd0, 3'd3, 16'd0}, "S: TX state word: idle, last reason link");
    // the view stays constant while refresh is low, even with events pending
    force dut.rx_bank.refresh = 1'b0;
    repeat (8) @(negedge core_clk);
    j0 = st_mrx_frames;
    build_tcp(PPORT, LPORT, 32'h1, 32'h1, ACK, 16'd512, 0, 0); rx_send(1);
    repeat (50) @(negedge core_clk);
    chk_eq(st_mrx_frames, j0, "S: view frozen while refresh = 0");
    release dut.rx_bank.refresh;
    repeat (50) @(negedge core_clk);
    chk_eq(st_mrx_frames, j0 + 1, "S: view catches up after refresh");
    expect_forwarded_all;

    // ============================================================== summary
    repeat (200) @(negedge core_clk);
    chk(exp_r == exp_w, "no pass-through frame lost");
    $display("");
    $display("%0d checks, %0d failures, %0d TX frames, %0d forwarded frames -> %0s",
             checks, errors, tcap_n, fwd_n, (errors == 0) ? "PASS" : "FAIL");
    $finish;
end

initial begin
    #100_000_000;
    $display("FAIL: watchdog timeout (%0d checks, %0d failures so far)", checks, errors);
    $finish;
end

endmodule
