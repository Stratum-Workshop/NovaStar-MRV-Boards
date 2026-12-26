// Directed testbench for rtl/tcp_engine.v. Verilog-2001, written for Icarus Verilog.
//
// STATUS: written offline 2026-12-03; 2026-12-04 PASS (1001 checks) in Icarus Verilog 13.0.
//
// What it does
//   * drives TCP segments into the IP RX port with correct (or deliberately wrong) checksums
//   * captures every transmitted segment, verifies length and TCP checksum, decodes fields
//   * models the GD32 side: ring push/commit/pop, commands, status reads
//   * runs scenarios A..H; each expectation checks exact seq/ack/flags/options/window
//
// Timing: ms_tick every MS_CYC clocks (scaled time), TIME_WAIT_MS = 50, RTO 20 ms. Real
// values are 1 ms / 2000 ms / 200 ms; the protocol logic is the same.
// Stimulus is applied on the falling edge; the DUT samples on the rising edge.
`timescale 1ns/1ps
module tb_tcp_engine;

`ifndef BUSY_ROM
`define BUSY_ROM "../rtl/busy503.hex"
`endif

// ------------------------------------------------------------------ clock, reset, ms tick
reg clk = 0;
always #8 clk = ~clk;                    // 62.5 MHz
reg rst = 1;
localparam MS_CYC = 400;
integer ms_cnt = 0;
reg ms_tick = 0;
always @(posedge clk) begin
    if (ms_cnt == MS_CYC - 1) begin ms_cnt <= 0; ms_tick <= 1; end
    else begin ms_cnt <= ms_cnt + 1; ms_tick <= 0; end
end

localparam [31:0] LIP = 32'hC0A8013C;    // board 192.168.1.60
localparam [31:0] PA  = 32'hC0A80120;    // peer  192.168.1.32
localparam [31:0] PB  = 32'hC0A80121;    // peer  192.168.1.33
localparam [7:0] FIN = 8'h01, SYN = 8'h02, RST = 8'h04, PSH = 8'h08, ACK = 8'h10;

// ------------------------------------------------------------------ DUT
reg  [15:0] idle_new_ms = 16'd1000, idle_ka_ms = 16'd1000;
reg         data_expect = 0;
reg         s_hdr_valid = 0; wire s_hdr_ready;
reg  [15:0] s_length = 0; reg [31:0] s_source_ip = 0;
reg  [7:0]  s_tdata = 0; reg s_tvalid = 0, s_tlast = 0;
wire        s_tready;
wire        m_hdr_valid; reg m_hdr_ready = 1;
wire [15:0] m_length; wire [7:0] m_protocol, m_ttl; wire [31:0] m_source_ip, m_dest_ip;
wire [7:0]  m_tdata; wire m_tvalid, m_tlast, m_tuser;
reg         m_tready = 1;
reg         tx_push = 0; reg [2:0] tx_push_slot = 0; reg [7:0] tx_push_data = 0;
reg         tx_commit = 0; reg [2:0] tx_commit_slot = 0;
reg         rx_pop = 0; reg [2:0] rx_pop_slot = 0; reg [2:0] rx_peek_slot = 0;
wire [7:0]  rx_peek_data;
reg         cmd_valid = 0; reg [2:0] cmd_slot = 0, cmd_code = 0;
reg  [31:0] cmd_ip = 0; reg [15:0] cmd_port = 0, cmd_lport = 0;
reg  [31:0] fp_snd_nxt = 0, fp_rcv_nxt = 0;
wire        cmd_busy;
wire [31:0] slot_state; wire [47:0] slot_flags; wire [79:0] slot_rx_avail; wire [87:0] slot_tx_free;
wire [2:0]  win_slot; wire [3:0] win_state; wire [31:0] win_peer_ip; wire [15:0] win_peer_port, win_local_port;
wire [31:0] win_snd_una, win_snd_nxt, win_rcv_nxt; wire [15:0] win_peer_wnd, win_peer_mss;
wire [3:0]  win_peer_ws; wire [7:0] win_retx; wire win_our_ws;
wire [23:0] cnt_rx_segs, cnt_rx_bad, cnt_rx_noslot, cnt_rx_ooo, cnt_tx_segs, cnt_rst_tx,
            cnt_retx, cnt_busy, cnt_sp_drop, cnt_accept;

tcp_engine #(.BUSY_ROM_FILE(`BUSY_ROM), .TIME_WAIT_MS(50)) dut (
    .clk(clk), .rst(rst), .local_ip(LIP), .ms_tick(ms_tick),
    .http_port(16'd80), .iperf_port(16'd5201), .listen_http(1'b1), .listen_iperf(1'b1),
    .data_expect(data_expect), .idle_new_ms(idle_new_ms), .idle_ka_ms(idle_ka_ms),
    .rto_init_ms(16'd20), .rto_max_retries(3'd3),
    .s_hdr_valid(s_hdr_valid), .s_hdr_ready(s_hdr_ready), .s_ihl(4'd5), .s_length(s_length),
    .s_protocol(8'd6), .s_source_ip(s_source_ip), .s_dest_ip(LIP),
    .s_tdata(s_tdata), .s_tvalid(s_tvalid), .s_tlast(s_tlast), .s_tuser(1'b0), .s_tready(s_tready),
    .m_hdr_valid(m_hdr_valid), .m_hdr_ready(m_hdr_ready), .m_length(m_length), .m_protocol(m_protocol),
    .m_ttl(m_ttl), .m_source_ip(m_source_ip), .m_dest_ip(m_dest_ip),
    .m_tdata(m_tdata), .m_tvalid(m_tvalid), .m_tlast(m_tlast), .m_tuser(m_tuser), .m_tready(m_tready),
    .tx_push(tx_push), .tx_push_slot(tx_push_slot), .tx_push_data(tx_push_data),
    .tx_commit(tx_commit), .tx_commit_slot(tx_commit_slot),
    .rx_pop(rx_pop), .rx_pop_slot(rx_pop_slot), .rx_peek_slot(rx_peek_slot), .rx_peek_data(rx_peek_data),
    .cmd_valid(cmd_valid), .cmd_slot(cmd_slot), .cmd_code(cmd_code), .cmd_ip(cmd_ip),
    .cmd_port(cmd_port), .cmd_lport(cmd_lport), .fp_snd_nxt(fp_snd_nxt), .fp_rcv_nxt(fp_rcv_nxt),
    .cmd_busy(cmd_busy), .slot_state(slot_state), .slot_flags(slot_flags),
    .slot_rx_avail(slot_rx_avail), .slot_tx_free(slot_tx_free),
    .win_slot(win_slot), .win_state(win_state), .win_peer_ip(win_peer_ip), .win_peer_port(win_peer_port),
    .win_local_port(win_local_port), .win_snd_una(win_snd_una), .win_snd_nxt(win_snd_nxt),
    .win_rcv_nxt(win_rcv_nxt), .win_peer_wnd(win_peer_wnd), .win_peer_ws(win_peer_ws),
    .win_peer_mss(win_peer_mss), .win_retx(win_retx), .win_our_ws(win_our_ws),
    .cnt_rx_segs(cnt_rx_segs), .cnt_rx_bad(cnt_rx_bad), .cnt_rx_noslot(cnt_rx_noslot),
    .cnt_rx_ooo(cnt_rx_ooo), .cnt_tx_segs(cnt_tx_segs), .cnt_rst_tx(cnt_rst_tx), .cnt_retx(cnt_retx),
    .cnt_busy(cnt_busy), .cnt_sp_drop(cnt_sp_drop), .cnt_accept(cnt_accept)
);

// ------------------------------------------------------------------ result bookkeeping
integer errors = 0, checks = 0;
task chk;
    input cond;
    input [8*72-1:0] msg;
    begin
        checks = checks + 1;
        if (!cond) begin
            errors = errors + 1;
            $display("  FAIL @%0t: %0s", $time, msg);
        end
    end
endtask

task chk_eq32;
    input [31:0] got, exp;
    input [8*48-1:0] what;
    begin
        checks = checks + 1;
        if (got !== exp) begin
            errors = errors + 1;
            $display("  FAIL @%0t: %0s = 0x%08h, expected 0x%08h", $time, what, got, exp);
        end
    end
endtask

function [3:0] st_of;   input integer s; begin st_of  = slot_state[s*4 +: 4];   end endfunction
function [5:0] fl_of;   input integer s; begin fl_of  = slot_flags[s*6 +: 6];   end endfunction
function [9:0] rxa_of;  input integer s; begin rxa_of = slot_rx_avail[s*10 +: 10]; end endfunction
function [10:0] txf_of; input integer s; begin txf_of = slot_tx_free[s*11 +: 11]; end endfunction
function        flag_of; input integer s, b; begin flag_of = slot_flags[s*6 + b]; end endfunction
localparam F_FINSEEN = 0, F_RESET = 1, F_TIMEOUT = 2, F_CONN = 4, F_CLOSED = 5;

localparam [3:0] ST_CLOSED = 0, ST_SYN_SENT = 1, ST_SYN_RCVD = 2, ST_EST = 3, ST_FW1 = 4, ST_FW2 = 5,
                 ST_CLOSE_WAIT = 6, ST_TIME_WAIT = 9, ST_FASTPATH = 10;

// ------------------------------------------------------------------ TX capture (monitor)
localparam MAXSEG = 256, PAYMAX = 600;
reg [31:0] c_dst   [0:MAXSEG-1];
reg [15:0] c_sport [0:MAXSEG-1];
reg [15:0] c_dport [0:MAXSEG-1];
reg [31:0] c_seq   [0:MAXSEG-1];
reg [31:0] c_ack   [0:MAXSEG-1];
reg [7:0]  c_flags [0:MAXSEG-1];
reg [15:0] c_wnd   [0:MAXSEG-1];
reg [15:0] c_len   [0:MAXSEG-1];
reg [15:0] c_mss   [0:MAXSEG-1];     // 0 = no option
reg [7:0]  c_ws    [0:MAXSEG-1];     // FF = no option
reg        c_ok    [0:MAXSEG-1];     // length and checksum correct
reg [7:0]  c_pay   [0:MAXSEG*PAYMAX-1];
integer cap_n = 0, rd_n = 0;

reg [7:0]  cbuf [0:2047];
integer    cb_n = 0;
reg [15:0] cur_len;
reg [31:0] cur_dst;
integer    k2, hl, ol, okind;
reg [31:0] csum;

always @(posedge clk) begin
    if (m_hdr_valid && m_hdr_ready) begin
        cb_n = 0; cur_len = m_length; cur_dst = m_dest_ip;
        if (m_protocol != 8'd6 || m_source_ip != LIP || m_ttl == 0)
            $display("  FAIL @%0t: bad IP header fields from DUT", $time);
    end
    if (m_tvalid && m_tready) begin
        cbuf[cb_n] = m_tdata; cb_n = cb_n + 1;
        if (m_tlast) begin
            // ---- decode and verify one segment
            hl = cbuf[12][7:4] * 4;
            c_dst[cap_n]   = cur_dst;
            c_sport[cap_n] = {cbuf[0], cbuf[1]};
            c_dport[cap_n] = {cbuf[2], cbuf[3]};
            c_seq[cap_n]   = {cbuf[4], cbuf[5], cbuf[6], cbuf[7]};
            c_ack[cap_n]   = {cbuf[8], cbuf[9], cbuf[10], cbuf[11]};
            c_flags[cap_n] = cbuf[13];
            c_wnd[cap_n]   = {cbuf[14], cbuf[15]};
            c_len[cap_n]   = cb_n - hl;
            c_mss[cap_n] = 0; c_ws[cap_n] = 8'hFF;
            ol = 20;
            while (ol < hl) begin
                okind = cbuf[ol];
                if (okind == 0) ol = hl;
                else if (okind == 1) ol = ol + 1;
                else begin
                    if (okind == 2) c_mss[cap_n] = {cbuf[ol+2], cbuf[ol+3]};
                    if (okind == 3) c_ws[cap_n] = cbuf[ol+2];
                    ol = ol + cbuf[ol+1];
                end
            end
            csum = LIP[31:16] + LIP[15:0] + cur_dst[31:16] + cur_dst[15:0] + 6 + cb_n;
            for (k2 = 0; k2 < cb_n; k2 = k2 + 2)
                csum = csum + {cbuf[k2], (k2 + 1 < cb_n) ? cbuf[k2+1] : 8'h00};
            csum = csum[15:0] + csum[31:16];
            csum = csum[15:0] + csum[31:16];
            c_ok[cap_n] = (csum[15:0] == 16'hFFFF) && (cur_len == 20 + cb_n) && (hl >= 20) && (hl <= cb_n);
            for (k2 = 0; k2 < cb_n - hl && k2 < PAYMAX; k2 = k2 + 1)
                c_pay[cap_n*PAYMAX + k2] = cbuf[hl + k2];
            $display("  [tx %0d] %08h:%0d -> :%0d seq=%08h ack=%08h fl=%02h wnd=%0d len=%0d%s",
                     cap_n, cur_dst, c_sport[cap_n], c_dport[cap_n], c_seq[cap_n], c_ack[cap_n],
                     c_flags[cap_n], c_wnd[cap_n], c_len[cap_n], c_ok[cap_n] ? "" : " BAD-CSUM/LEN");
            cap_n = cap_n + 1;
        end
    end
end

// optional pseudo-random backpressure on the TX payload
reg bp_en = 1;
reg [15:0] bp_lfsr = 16'hBEEF;
always @(negedge clk) begin
    bp_lfsr = {bp_lfsr[14:0], bp_lfsr[15] ^ bp_lfsr[13] ^ bp_lfsr[12] ^ bp_lfsr[10]};
    m_tready = bp_en ? (bp_lfsr[1:0] != 2'b00) : 1'b1;
end

// expected-segment fields loaded by expect_seg
reg [31:0] e_dst, e_seq, e_ack; reg [15:0] e_sport, e_dport, e_wnd, e_len, e_mss; reg [7:0] e_flags, e_ws;
integer e_idx;

task expect_seg;                       // wait for the next captured segment
    input integer timeout;
    input [8*40-1:0] what;
    integer t;
    begin
        t = 0;
        while (cap_n <= rd_n && t < timeout) begin @(negedge clk); t = t + 1; end
        checks = checks + 1;
        if (cap_n <= rd_n) begin
            errors = errors + 1;
            $display("  FAIL @%0t: no segment for '%0s' within %0d cycles", $time, what, timeout);
            e_dst = 0; e_seq = 0; e_ack = 0; e_flags = 0; e_len = 0; e_mss = 0; e_ws = 8'hFF; e_wnd = 0;
            e_idx = -1;
        end else begin
            e_idx = rd_n;
            e_dst = c_dst[rd_n]; e_sport = c_sport[rd_n]; e_dport = c_dport[rd_n];
            e_seq = c_seq[rd_n]; e_ack = c_ack[rd_n]; e_flags = c_flags[rd_n]; e_wnd = c_wnd[rd_n];
            e_len = c_len[rd_n]; e_mss = c_mss[rd_n]; e_ws = c_ws[rd_n];
            if (!c_ok[rd_n]) begin
                errors = errors + 1;
                $display("  FAIL @%0t: segment %0d for '%0s' has a bad checksum or length", $time, rd_n, what);
            end
            rd_n = rd_n + 1;
        end
    end
endtask

task expect_none;
    input integer cycles;
    input [8*40-1:0] what;
    begin
        repeat (cycles) @(negedge clk);
        checks = checks + 1;
        if (cap_n != rd_n) begin
            errors = errors + 1;
            $display("  FAIL @%0t: unexpected segment(s) during '%0s' (first: flags %02h seq %08h)",
                     $time, what, c_flags[rd_n], c_seq[rd_n]);
            rd_n = cap_n;
        end
    end
endtask

task expect_hdr;                       // compare the loaded segment with expectations
    input [31:0] dst; input [15:0] sport, dport; input [31:0] seq, ack; input [7:0] flags;
    input [15:0] len;
    begin
        chk_eq32(e_dst, dst, "dst ip");
        chk_eq32({16'd0, e_sport}, {16'd0, sport}, "src port");
        chk_eq32({16'd0, e_dport}, {16'd0, dport}, "dst port");
        chk_eq32(e_seq, seq, "seq");
        chk_eq32(e_ack, ack, "ack");
        chk_eq32({24'd0, e_flags}, {24'd0, flags}, "flags");
        chk_eq32({16'd0, e_len}, {16'd0, len}, "payload length");
    end
endtask

// ------------------------------------------------------------------ RX driver (peer -> DUT)
reg [7:0] txp [0:2047];                // payload the peer sends
reg [7:0] sb  [0:2047];                // segment being built
integer   n_sb, hlen_b, kk;
reg [31:0] sum_b;

task send_seg;
    input [31:0] src; input [15:0] sport, dport; input [31:0] seq, ack; input [7:0] flags;
    input [15:0] wnd; input [15:0] mss; input [7:0] ws; input integer len; input corrupt;
    begin
        hlen_b = 20 + ((mss != 0) ? 4 : 0) + ((ws != 8'hFF) ? 4 : 0);
        sb[0] = sport[15:8]; sb[1] = sport[7:0]; sb[2] = dport[15:8]; sb[3] = dport[7:0];
        sb[4] = seq[31:24]; sb[5] = seq[23:16]; sb[6] = seq[15:8]; sb[7] = seq[7:0];
        sb[8] = ack[31:24]; sb[9] = ack[23:16]; sb[10] = ack[15:8]; sb[11] = ack[7:0];
        sb[12] = (hlen_b / 4) << 4; sb[13] = flags; sb[14] = wnd[15:8]; sb[15] = wnd[7:0];
        sb[16] = 0; sb[17] = 0; sb[18] = 0; sb[19] = 0;
        kk = 20;
        if (mss != 0) begin sb[kk] = 2; sb[kk+1] = 4; sb[kk+2] = mss[15:8]; sb[kk+3] = mss[7:0]; kk = kk + 4; end
        if (ws != 8'hFF) begin sb[kk] = 1; sb[kk+1] = 3; sb[kk+2] = 3; sb[kk+3] = ws; kk = kk + 4; end
        for (kk = 0; kk < len; kk = kk + 1) sb[hlen_b + kk] = txp[kk];
        n_sb = hlen_b + len;
        sum_b = src[31:16] + src[15:0] + LIP[31:16] + LIP[15:0] + 6 + n_sb;
        for (kk = 0; kk < n_sb; kk = kk + 2)
            sum_b = sum_b + {sb[kk], (kk + 1 < n_sb) ? sb[kk+1] : 8'h00};
        sum_b = sum_b[15:0] + sum_b[31:16];
        sum_b = sum_b[15:0] + sum_b[31:16];
        sum_b = ~sum_b;
        sb[16] = sum_b[15:8]; sb[17] = sum_b[7:0] ^ (corrupt ? 8'h5A : 8'h00);
        // IP header handshake
        @(negedge clk);
        s_hdr_valid = 1; s_length = 20 + n_sb; s_source_ip = src;
        while (!s_hdr_ready) @(negedge clk);
        @(negedge clk);
        s_hdr_valid = 0;
        // payload (TCP header + data)
        for (kk = 0; kk < n_sb; kk = kk + 1) begin
            s_tdata = sb[kk]; s_tvalid = 1; s_tlast = (kk == n_sb - 1);
            while (!s_tready) @(negedge clk);
            @(negedge clk);
        end
        s_tvalid = 0; s_tlast = 0;
    end
endtask

// ------------------------------------------------------------------ GD32 model
reg [7:0] rxg [0:2047];                // bytes popped by the GD32
integer   gi;

task gd_push;                          // push n bytes of pattern (seed + i), then commit
    input integer slot; input integer n; input [7:0] seed; input commit;
    begin
        for (gi = 0; gi < n; gi = gi + 1) begin
            while (txf_of(slot) == 0) @(negedge clk);
            tx_push = 1; tx_push_slot = slot; tx_push_data = seed + gi[7:0];
            @(negedge clk); tx_push = 0;
            @(negedge clk);
        end
        if (commit) begin
            tx_commit = 1; tx_commit_slot = slot; @(negedge clk); tx_commit = 0;
        end
    end
endtask

task gd_pop;                           // pop n bytes into rxg
    input integer slot; input integer n;
    begin
        rx_peek_slot = slot;
        for (gi = 0; gi < n; gi = gi + 1) begin
            repeat (2) @(negedge clk);
            rxg[gi] = rx_peek_data;
            rx_pop = 1; rx_pop_slot = slot; @(negedge clk); rx_pop = 0;
        end
        repeat (2) @(negedge clk);
    end
endtask

task gd_cmd;
    input integer slot; input [2:0] code;
    begin
        while (cmd_busy) @(negedge clk);
        cmd_valid = 1; cmd_slot = slot; cmd_code = code; @(negedge clk); cmd_valid = 0;
        @(negedge clk);
        while (cmd_busy) @(negedge clk);
        repeat (4) @(negedge clk);          // STORE has completed
    end
endtask

localparam [2:0] C_CLOSE = 1, C_ABORT = 2, C_CONNECT = 3, C_ACKEV = 4, C_SELECT = 5,
                 C_FP_HANDOFF = 6, C_FP_RESUME = 7;

task wait_ms; input integer ms; begin repeat (ms * MS_CYC) @(negedge clk); end endtask

// ------------------------------------------------------------------ helpers built on the above
reg [31:0] iss;                        // the DUT's ISS of the connection just opened
task open_passive;                     // SYN -> SYN-ACK check -> ACK; leaves iss set
    input [31:0] src; input [15:0] sport, dport; input [31:0] cisn;
    input [15:0] exp_mss; input [7:0] peer_ws; input [7:0] exp_ws;
    begin
        send_seg(src, sport, dport, cisn, 0, SYN, 16'd64240, 16'd1460, peer_ws, 0, 0);
        expect_seg(3000, "SYN-ACK");
        expect_hdr(src, dport, sport, e_seq, cisn + 1, SYN | ACK, 0);
        chk_eq32({16'd0, e_mss}, {16'd0, exp_mss}, "SYN-ACK MSS option");
        chk_eq32({24'd0, e_ws}, {24'd0, exp_ws}, "SYN-ACK WS option (FF = absent)");
        chk_eq32({16'd0, e_wnd}, 32'd512, "SYN-ACK window (unscaled)");
        iss = e_seq;
        send_seg(src, sport, dport, cisn + 1, iss + 1, ACK, 16'd64240, 0, 8'hFF, 0, 0);
        expect_none(300, "after handshake ACK");
    end
endtask

// ------------------------------------------------------------------ scenarios
reg [31:0] c_iss, s_snd, s_rcv;
integer i, s, retx0, bad0, ooo0, busy0;
reg [8*12-1:0] http503;

initial begin
`ifdef DUMP
    $dumpfile("tb_tcp_engine.vcd");
    $dumpvars(0, tb_tcp_engine);
`endif
    for (i = 0; i < 2048; i = i + 1) txp[i] = i[7:0] ^ 8'hA5;
    repeat (10) @(negedge clk);
    rst = 0;
    repeat (40) @(negedge clk);

    // ============================================================== A. HTTP lifecycle
    $display("A. passive open, request, 600-byte response, active close, TIME_WAIT");
    open_passive(PA, 16'd50001, 16'd80, 32'd1000, 16'd536, 8'hFF, 8'hFF);
    chk(st_of(0) == ST_EST, "A: slot 0 ESTABLISHED");
    chk(flag_of(0, F_CONN), "A: slot 0 'connected' flag");
    gd_cmd(0, C_ACKEV);
    chk(fl_of(0) == 0, "A: flags cleared by ACK_EVENT");
    // request: 18 bytes
    send_seg(PA, 16'd50001, 16'd80, 32'd1001, iss + 1, PSH | ACK, 16'd64240, 0, 8'hFF, 18, 0);
    expect_seg(3000, "ACK of request");
    expect_hdr(PA, 80, 50001, iss + 1, 32'd1019, ACK, 0);
    chk_eq32({16'd0, e_wnd}, 32'd494, "A: window after 18 unread bytes");
    chk(rxa_of(0) == 18, "A: RX_AVAIL = 18");
    gd_pop(0, 18);
    for (i = 0; i < 18; i = i + 1) chk(rxg[i] == txp[i], "A: popped request byte");
    chk(rxa_of(0) == 0, "A: RX_AVAIL = 0 after pop");
    // response: 600 bytes, nothing may leave before the commit
    gd_push(0, 600, 8'h10, 0);
    expect_none(500, "pushed but not committed");
    tx_commit = 1; tx_commit_slot = 0; @(negedge clk); tx_commit = 0;
    expect_seg(6000, "response segment 1");
    expect_hdr(PA, 80, 50001, iss + 1, 32'd1019, ACK | PSH, 536);
    for (i = 0; i < 536; i = i + 1) chk(c_pay[e_idx*PAYMAX + i] == 8'h10 + i[7:0], "A: payload byte seg 1");
    chk_eq32({16'd0, e_wnd}, 32'd512, "A: window after pop");
    expect_seg(6000, "response segment 2");
    expect_hdr(PA, 80, 50001, iss + 537, 32'd1019, ACK | PSH, 64);
    for (i = 0; i < 64; i = i + 1) chk(c_pay[e_idx*PAYMAX + i] == 8'h10 + i[7:0] + 8'd24, "A: payload byte seg 2"); // 536 mod 256
    send_seg(PA, 16'd50001, 16'd80, 32'd1019, iss + 601, ACK, 16'd64240, 0, 8'hFF, 0, 0);
    expect_none(300, "after ACK of all data");
    // board closes first
    gd_cmd(0, C_CLOSE);
    expect_seg(3000, "FIN");
    expect_hdr(PA, 80, 50001, iss + 601, 32'd1019, ACK | FIN, 0);
    chk(st_of(0) == ST_FW1, "A: FIN_WAIT_1");
    send_seg(PA, 16'd50001, 16'd80, 32'd1019, iss + 602, ACK, 16'd64240, 0, 8'hFF, 0, 0);
    repeat (50) @(negedge clk);
    chk(st_of(0) == ST_FW2, "A: FIN_WAIT_2");
    send_seg(PA, 16'd50001, 16'd80, 32'd1019, iss + 602, FIN | ACK, 16'd64240, 0, 8'hFF, 0, 0);
    expect_seg(3000, "ACK of peer FIN");
    expect_hdr(PA, 80, 50001, iss + 602, 32'd1020, ACK, 0);
    chk(st_of(0) == ST_TIME_WAIT, "A: TIME_WAIT");
    chk(flag_of(0, F_FINSEEN), "A: FIN-seen flag");
    chk(rxa_of(0) == 0, "A: FIN is not counted as RX data");
    wait_ms(60);
    chk(st_of(0) == ST_CLOSED && flag_of(0, F_CLOSED), "A: CLOSED + closed flag after TIME_WAIT");
    gd_cmd(0, C_ACKEV);
    chk(fl_of(0) == 0 && st_of(0) == ST_CLOSED, "A: slot 0 free again");

    // ============================================================== B. errors, retransmission, peer RST
    $display("B. bad checksum, out-of-order, RTO retransmission, peer RST");
    open_passive(PA, 16'd50002, 16'd80, 32'd2000, 16'd536, 8'hFF, 8'hFF);
    bad0 = cnt_rx_bad; ooo0 = cnt_rx_ooo; retx0 = cnt_retx;
    send_seg(PA, 16'd50002, 16'd80, 32'd2001, iss + 1, PSH | ACK, 16'd64240, 0, 8'hFF, 10, 1);
    expect_none(500, "corrupted segment");
    chk(cnt_rx_bad == bad0 + 1, "B: bad-checksum counter");
    chk(rxa_of(0) == 0, "B: corrupted payload not delivered");
    send_seg(PA, 16'd50002, 16'd80, 32'd2101, iss + 1, PSH | ACK, 16'd64240, 0, 8'hFF, 10, 0);
    expect_seg(3000, "duplicate ACK for out-of-order data");
    expect_hdr(PA, 80, 50002, iss + 1, 32'd2001, ACK, 0);
    chk(cnt_rx_ooo == ooo0 + 1, "B: out-of-order counter");
    chk(rxa_of(0) == 0, "B: out-of-order payload not delivered");
    gd_push(0, 10, 8'h40, 1);
    expect_seg(3000, "data");
    expect_hdr(PA, 80, 50002, iss + 1, 32'd2001, ACK | PSH, 10);
    expect_seg(30 * MS_CYC, "retransmission after RTO");
    expect_hdr(PA, 80, 50002, iss + 1, 32'd2001, ACK | PSH, 10);
    chk(cnt_retx == retx0 + 1, "B: RTO counter");
    send_seg(PA, 16'd50002, 16'd80, 32'd2001, iss + 11, ACK, 16'd64240, 0, 8'hFF, 0, 0);
    expect_none(60 * MS_CYC, "no retransmission once acknowledged");
    send_seg(PA, 16'd50002, 16'd80, 32'd2001, 0, RST, 16'd0, 0, 8'hFF, 0, 0);
    repeat (50) @(negedge clk);
    chk(st_of(0) == ST_CLOSED && flag_of(0, F_RESET) && flag_of(0, F_CLOSED), "B: peer RST -> CLOSED, reset + closed flags");
    expect_none(200, "no answer to RST");
    gd_cmd(0, C_ACKEV);

    // ============================================================== C. closed port
    $display("C. SYN to a closed port");
    send_seg(PA, 16'd50003, 16'd81, 32'd3000, 0, SYN, 16'd64240, 16'd1460, 8'hFF, 0, 0);
    expect_seg(3000, "RST for closed port");
    expect_hdr(PA, 81, 50003, 32'd0, 32'd3001, RST | ACK, 0);
    send_seg(PA, 16'd50004, 16'd80, 32'd3100, 32'h12345678, ACK, 16'd64240, 0, 8'hFF, 0, 0);
    expect_seg(3000, "RST for an ACK to no connection");
    expect_hdr(PA, 80, 50004, 32'h12345678, 32'd0, RST, 0);

    // ============================================================== D. idle timeout
    $display("D. idle timeout of a connection that never sends a request");
    idle_new_ms = 16'd10;
    open_passive(PA, 16'd50005, 16'd80, 32'd4000, 16'd536, 8'hFF, 8'hFF);
    expect_seg(20 * MS_CYC, "RST on idle timeout");
    expect_hdr(PA, 80, 50005, iss + 1, 32'd4001, RST | ACK, 0);
    repeat (50) @(negedge clk);
    chk(st_of(0) == ST_CLOSED && flag_of(0, F_TIMEOUT) && flag_of(0, F_CLOSED), "D: CLOSED + timed-out flag");
    gd_cmd(0, C_ACKEV);
    idle_new_ms = 16'd1000;

    // ============================================================== E. sixth HTTP client -> 503
    $display("E. six HTTP slots busy, seventh client gets the stateless 503");
    for (s = 0; s < 6; s = s + 1) begin
        open_passive(PA, 16'd51000 + s, 16'd80, 32'd10000 * (s + 1), 16'd536, 8'hFF, 8'hFF);
        chk(st_of(s) == ST_EST, "E: HTTP slot established");
    end
    busy0 = cnt_busy;
    send_seg(PB, 16'd52000, 16'd80, 32'd90000, 0, SYN, 16'd64240, 16'd1460, 8'hFF, 0, 0);
    expect_seg(3000, "busy SYN-ACK");
    expect_hdr(PB, 80, 52000, e_seq, 32'd90001, SYN | ACK, 0);
    chk_eq32({16'd0, e_mss}, 32'd536, "E: busy SYN-ACK MSS");
    c_iss = e_seq;
    for (s = 0; s < 6; s = s + 1) chk(st_of(s) == ST_EST, "E: existing sessions untouched");
    send_seg(PB, 16'd52000, 16'd80, 32'd90001, c_iss + 1, ACK, 16'd64240, 0, 8'hFF, 0, 0);
    expect_none(300, "busy: pure ACK is not answered");
    send_seg(PB, 16'd52000, 16'd80, 32'd90001, c_iss + 1, PSH | ACK, 16'd64240, 0, 8'hFF, 40, 0);
    expect_seg(6000, "503 response");
    expect_hdr(PB, 80, 52000, c_iss + 1, 32'd90041, ACK | PSH | FIN, 239);
    http503 = "HTTP/1.1 503";
    for (i = 0; i < 12; i = i + 1)
        chk(c_pay[e_idx*PAYMAX + i] == http503[8*(11 - i) +: 8], "E: 503 status line");
    chk(cnt_busy == busy0 + 1, "E: busy counter");
    send_seg(PB, 16'd52000, 16'd80, 32'd90041, c_iss + 241, FIN | ACK, 16'd64240, 0, 8'hFF, 0, 0);
    expect_seg(3000, "ACK of the busy client's FIN");
    expect_hdr(PB, 80, 52000, c_iss + 241, 32'd90042, ACK, 0);
    for (s = 0; s < 6; s = s + 1) begin
        gd_cmd(s, C_ABORT);
        expect_seg(3000, "RST on ABORT");
        chk_eq32({24'd0, e_flags}, {24'd0, RST | ACK}, "E: ABORT sends RST|ACK");
        gd_cmd(s, C_ACKEV);
        chk(st_of(s) == ST_CLOSED && fl_of(s) == 0, "E: aborted slot free");
    end

    // ============================================================== F. iperf3 control, data, busy
    $display("F. iperf3 control slot, data slot with window scaling, third client busy (0xFF)");
    open_passive(PA, 16'd53000, 16'd5201, 32'd20000, 16'd536, 8'h08, 8'hFF);
    chk(st_of(6) == ST_EST, "F: control connection on slot 6");
    data_expect = 1;
    open_passive(PA, 16'd53001, 16'd5201, 32'd30000, 16'd1460, 8'h08, 8'h07);
    chk(st_of(7) == ST_EST, "F: data connection on slot 7");
    // the data slot now advertises a scaled window: 512 >> 7 = 4
    send_seg(PA, 16'd53001, 16'd5201, 32'd30001, iss + 1, PSH | ACK, 16'd64240, 0, 8'hFF, 37, 0);
    expect_seg(3000, "ACK of the iperf3 cookie on slot 7");
    expect_hdr(PA, 5201, 53001, iss + 1, 32'd30038, ACK, 0);
    chk_eq32({16'd0, e_wnd}, 32'd3, "F: scaled window (512-37)>>7");
    gd_pop(7, 37);
    s_snd = iss + 1; s_rcv = 32'd30038;
    send_seg(PB, 16'd53002, 16'd5201, 32'd40000, 0, SYN, 16'd64240, 16'd1460, 8'hFF, 0, 0);
    expect_seg(3000, "busy SYN-ACK on the iperf3 port");
    c_iss = e_seq;
    chk_eq32({24'd0, e_flags}, {24'd0, SYN | ACK}, "F: busy SYN-ACK flags");
    send_seg(PB, 16'd53002, 16'd5201, 32'd40001, c_iss + 1, PSH | ACK, 16'd64240, 0, 8'hFF, 37, 0);
    expect_seg(3000, "ACCESS_DENIED byte");
    expect_hdr(PB, 5201, 53002, c_iss + 1, 32'd40038, ACK | PSH | FIN, 1);
    chk(c_pay[e_idx*PAYMAX] == 8'hFF, "F: payload is 0xFF (ACCESS_DENIED)");

    // ============================================================== G. fast-path handoff and resume
    $display("G. slot 7 handed to the fast path and resumed");
    gd_cmd(7, C_SELECT);
    chk_eq32(win_snd_nxt, s_snd, "G: SELECT snd_nxt");
    chk_eq32(win_rcv_nxt, s_rcv, "G: SELECT rcv_nxt");
    chk(win_our_ws && win_peer_ws == 4'd8, "G: window scaling negotiated both ways");
    gd_cmd(7, C_FP_HANDOFF);
    chk(st_of(7) == ST_FASTPATH, "G: FASTPATH");
    send_seg(PA, 16'd53001, 16'd5201, s_rcv, s_snd, PSH | ACK, 16'd64240, 0, 8'hFF, 100, 0);
    expect_none(500, "slow path ignores fast-path segments");
    fp_snd_nxt = s_snd + 32'd1000000; fp_rcv_nxt = s_rcv + 32'd5000000;
    gd_cmd(7, C_FP_RESUME);
    expect_seg(3000, "ACK after resume");
    expect_hdr(PA, 5201, 53001, s_snd + 32'd1000000, s_rcv + 32'd5000000, ACK, 0);
    chk(st_of(7) == ST_EST, "G: ESTABLISHED after resume");
    chk(rxa_of(7) == 0, "G: no phantom RX data after resume");

    // ============================================================== H. active open (board as iperf3 client)
    $display("H. abort slots 6/7, active open from slot 6");
    gd_cmd(6, C_ABORT); expect_seg(3000, "RST slot 6"); gd_cmd(6, C_ACKEV);
    gd_cmd(7, C_ABORT); expect_seg(3000, "RST slot 7"); gd_cmd(7, C_ACKEV);
    data_expect = 0;
    cmd_ip = PA; cmd_port = 16'd5201; cmd_lport = 16'd40000;
    gd_cmd(6, C_CONNECT);
    expect_seg(3000, "SYN");
    expect_hdr(PA, 40000, 5201, e_seq, 32'd0, SYN, 0);
    chk_eq32({16'd0, e_mss}, 32'd536, "H: SYN MSS");
    chk(e_ws == 8'hFF, "H: no WS option on slot 6");
    iss = e_seq;
    chk(st_of(6) == ST_SYN_SENT, "H: SYN_SENT");
    send_seg(PA, 16'd5201, 16'd40000, 32'd7000, iss + 1, SYN | ACK, 16'd64240, 16'd1460, 8'hFF, 0, 0);
    expect_seg(3000, "ACK completing the active open");
    expect_hdr(PA, 40000, 5201, iss + 1, 32'd7001, ACK, 0);
    chk(st_of(6) == ST_EST && flag_of(6, F_CONN), "H: ESTABLISHED + connected flag");
    gd_push(6, 37, 8'h61, 1);
    expect_seg(6000, "cookie sent by the board");
    expect_hdr(PA, 40000, 5201, iss + 1, 32'd7001, ACK | PSH, 37);

    // ============================================================== summary
    repeat (100) @(negedge clk);
    chk(cnt_sp_drop == 0, "no stateless replies dropped");
    $display("");
    $display("%0d checks, %0d failures, %0d segments captured -> %0s",
             checks, errors, cap_n, (errors == 0) ? "PASS" : "FAIL");
    $finish;
end

// global watchdog
initial begin
    #200_000_000;
    $display("FAIL: watchdog timeout (%0d checks, %0d failures so far)", checks, errors);
    $finish;
end

endmodule
