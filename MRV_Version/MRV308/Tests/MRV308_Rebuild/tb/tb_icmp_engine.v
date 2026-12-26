// MRV308_Rebuild - directed testbench for rtl/icmp_engine.v (Icarus, -g2005).
// STATUS: written offline 2026-12-03; 2026-12-04 PASS in Icarus Verilog 13.0.
//
// The IP RX side is driven like verilog-ethernet ip_complete's payload output (header
// beat, then payload bytes with tlast); the IP TX side is captured with random tready /
// hdr_ready backpressure, and every transmitted ICMP message is checked for a valid
// RFC 1071 checksum by recomputing it from the captured bytes.
// Echo responder:
//   E1 56-byte request -> reply (type 0, same id/seq/data, valid checksum, dest = source)
//   E2 odd 33-byte payload            E3 zero-length payload (seq is the LAST byte)
//   E4 bad checksum -> dropped        E5 1100-byte payload -> drop_oversize
//   E6 not our address -> drained     E7 UDP protocol -> drained   E8 IHL 6 -> ignored
//   E9 tuser error -> dropped         E10 request while a reply waits -> drop_busy
// Ping client (now_us advances 1 per 4 clocks, ms_tick every 4000 clocks):
//   P1 count 3, size 32: requests valid (type 8, zero payload, checksum), peer replies
//      after a known delay -> ring entries with seq and RTT within the expected window
//   P2 duplicate reply -> ping_dup, not a second RTT    P3 reply from a wrong source -> ignored
//   P4 late reply (> timeout) -> ping_late              P5 size 0 ping -> reply matched
//   P6 busy clears after the last timeout; ring pop
`timescale 1ns/1ps
module tb_icmp_engine;

reg clk = 0;
always #5 clk = ~clk;
reg rst = 1;

localparam [31:0] LOCAL = 32'hC0A80139;      // 192.168.1.57
localparam [31:0] PEER  = 32'hC0A8010A;      // 192.168.1.10

reg [47:0] now_us = 0;
reg [1:0]  us_div = 0;
reg [11:0] ms_div = 0;
reg        ms_tick = 0;
always @(posedge clk) begin
    us_div <= us_div + 1'b1;
    if (us_div == 2'd3) now_us <= now_us + 1;
    ms_div <= (ms_div == 12'd3999) ? 12'd0 : ms_div + 1'b1;
    ms_tick <= (ms_div == 12'd3999);
end

// RX drive
reg        s_hdr_valid = 0;
wire       s_hdr_ready;
reg [3:0]  s_ihl = 5;
reg [15:0] s_length = 0;
reg [7:0]  s_protocol = 1;
reg [31:0] s_source_ip = 0, s_dest_ip = 0;
reg [7:0]  s_tdata = 0;
reg        s_tvalid = 0, s_tlast = 0, s_tuser = 0;
wire       s_tready;
// TX capture
wire       m_hdr_valid; reg m_hdr_ready = 0;
wire [15:0] m_length; wire [7:0] m_protocol, m_ttl; wire [31:0] m_source_ip, m_dest_ip;
wire [7:0] m_tdata; wire m_tvalid, m_tlast, m_tuser; reg m_tready = 0;
// ping control
reg [31:0] ping_target = PEER; reg [15:0] ping_id = 16'h4D52; reg [10:0] ping_size = 32;
reg [9:0]  ping_count = 3; reg [15:0] ping_interval_ms = 10; reg [31:0] ping_timeout_us = 5000;
reg        ping_go = 0, ping_stop = 0, res_pop = 0;
wire       ping_busy; wire [9:0] ping_sent, ping_received, ping_late, ping_dup;
wire [5:0] res_count; wire [15:0] res_seq; wire [31:0] res_rtt_us; wire [9:0] res_overflow;
wire [23:0] echo_rx, echo_tx, drop_busy, drop_oversize, drop_badsum;

icmp_engine #(.MAX_DATA(1024)) dut (
    .clk(clk), .rst(rst), .local_ip(LOCAL), .now_us(now_us), .ms_tick(ms_tick),
    .s_hdr_valid(s_hdr_valid), .s_hdr_ready(s_hdr_ready), .s_ihl(s_ihl), .s_length(s_length),
    .s_protocol(s_protocol), .s_source_ip(s_source_ip), .s_dest_ip(s_dest_ip),
    .s_tdata(s_tdata), .s_tvalid(s_tvalid), .s_tlast(s_tlast), .s_tuser(s_tuser), .s_tready(s_tready),
    .m_hdr_valid(m_hdr_valid), .m_hdr_ready(m_hdr_ready), .m_length(m_length), .m_protocol(m_protocol),
    .m_ttl(m_ttl), .m_source_ip(m_source_ip), .m_dest_ip(m_dest_ip), .m_tdata(m_tdata),
    .m_tvalid(m_tvalid), .m_tlast(m_tlast), .m_tuser(m_tuser), .m_tready(m_tready),
    .ping_target(ping_target), .ping_id(ping_id), .ping_size(ping_size), .ping_count(ping_count),
    .ping_interval_ms(ping_interval_ms), .ping_timeout_us(ping_timeout_us),
    .ping_go(ping_go), .ping_stop(ping_stop), .ping_busy(ping_busy), .ping_sent(ping_sent),
    .ping_received(ping_received), .ping_late(ping_late), .ping_dup(ping_dup),
    .res_pop(res_pop), .res_count(res_count), .res_seq(res_seq), .res_rtt_us(res_rtt_us),
    .res_overflow(res_overflow), .echo_rx(echo_rx), .echo_tx(echo_tx), .drop_busy(drop_busy),
    .drop_oversize(drop_oversize), .drop_badsum(drop_badsum));

integer errors = 0;
task check(input cond, input [8*72-1:0] what);
    begin if (!cond) begin $display("ERROR %0s (t=%0t)", what, $time); errors = errors + 1; end end
endtask

// ------------------------------------------------------------------ RX driver
reg [7:0] pkt [0:2047];                       // ICMP message bytes
function [15:0] csum16;                       // RFC 1071 over pkt[0..n-1] with bytes 2,3 taken as 0
    input integer n;
    integer j; reg [31:0] s;
    begin
        s = 0;
        for (j = 0; j < n; j = j + 2)
            if (j != 2) s = s + {pkt[j], (j + 1 < n) ? pkt[j + 1] : 8'h00};
        s = (s & 32'hFFFF) + (s >> 16); s = (s & 32'hFFFF) + (s >> 16);
        csum16 = ~s[15:0];
    end
endfunction

// builds an ICMP message of type t, id, seq and n data bytes (pattern), with a valid checksum
task build(input [7:0] t, input [15:0] id, input [15:0] seq, input integer n);
    integer j; reg [15:0] c;
    begin
        pkt[0] = t; pkt[1] = 0; pkt[2] = 0; pkt[3] = 0;
        pkt[4] = id[15:8]; pkt[5] = id[7:0]; pkt[6] = seq[15:8]; pkt[7] = seq[7:0];
        for (j = 0; j < n; j = j + 1) pkt[8 + j] = j[7:0] ^ 8'h3C;
        c = csum16(8 + n); pkt[2] = c[15:8]; pkt[3] = c[7:0];
    end
endtask

// sends pkt[0..len-1] as the payload of an IP packet (IP total length = 20 + len).
// Signals change at the falling edge; ready (combinational from DUT registers) is checked
// at the falling edge too, so a beat is known to be accepted by the following rising edge.
task send_ip(input [31:0] src, input [31:0] dst, input [7:0] proto, input [3:0] ihl, input integer len, input err_last);
    integer j;
    begin
        @(negedge clk);
        s_source_ip = src; s_dest_ip = dst; s_protocol = proto; s_ihl = ihl; s_length = 20 + len;
        s_hdr_valid = 1;
        while (!s_hdr_ready) @(negedge clk);
        @(negedge clk);                                  // accepted at the rising edge in between
        s_hdr_valid = 0;
        for (j = 0; j < len; j = j + 1) begin
            s_tdata = pkt[j]; s_tvalid = 1; s_tlast = (j == len - 1); s_tuser = err_last && (j == len - 1);
            while (!s_tready) @(negedge clk);
            @(negedge clk);
            if ($random % 4 == 0) begin s_tvalid = 0; s_tlast = 0; @(negedge clk); end   // source gaps
        end
        s_tvalid = 0; s_tlast = 0; s_tuser = 0;
    end
endtask

// ------------------------------------------------------------------ TX capture
reg [7:0]  cap [0:2047];
integer    cap_n = 0, n_tx = 0;
reg [31:0] cap_dst; reg [15:0] cap_len;
reg        cap_done = 0, stall_tx = 0;
always @(posedge clk) begin
    m_hdr_ready <= !stall_tx && ($random % 3 != 0);
    m_tready    <= !stall_tx && ($random % 3 != 0);
    if (m_hdr_valid && m_hdr_ready) begin
        cap_n = 0; cap_dst <= m_dest_ip; cap_len <= m_length; cap_done <= 0;
        if (m_protocol != 8'd1 || m_ttl == 0 || m_source_ip != LOCAL) begin $display("ERROR TX header fields"); errors = errors + 1; end
    end
    if (m_tvalid && m_tready) begin
        cap[cap_n] = m_tdata; cap_n = cap_n + 1;
        if (m_tlast) begin
            cap_done <= 1; n_tx = n_tx + 1;
            if (cap_len != 20 + cap_n) begin $display("ERROR TX length %0d vs %0d bytes", cap_len, cap_n); errors = errors + 1; end
        end
    end
end
function cap_csum_ok;
    input integer n;
    integer j; reg [31:0] s;
    begin
        s = 0;
        for (j = 0; j < n; j = j + 2) s = s + {cap[j], (j + 1 < n) ? cap[j + 1] : 8'h00};
        s = (s & 32'hFFFF) + (s >> 16); s = (s & 32'hFFFF) + (s >> 16);
        cap_csum_ok = (s[15:0] == 16'hFFFF);
    end
endfunction
task wait_tx(input integer max_cycles, output ok);
    integer c;
    begin
        ok = 0;
        for (c = 0; c < max_cycles && !ok; c = c + 1) begin @(posedge clk); if (cap_done) ok = 1; end
        @(posedge clk); cap_done = 0;
    end
endtask

// ------------------------------------------------------------------ echo responder
task echo_case(input [8*24-1:0] name, input integer n, input [15:0] seq);
    reg ok; integer j; integer tx0;
    begin
        tx0 = echo_tx;
        build(8'd8, 16'h1234, seq, n);
        send_ip(PEER, LOCAL, 8'd1, 4'd5, 8 + n, 1'b0);
        wait_tx(20000, ok);
        check(ok, {name, ": reply sent"});
        if (ok) begin
            check(cap_dst == PEER, {name, ": reply to the source"});
            check(cap_n == 8 + n, {name, ": reply length"});
            check(cap[0] == 8'd0 && cap[1] == 8'd0, {name, ": type 0 code 0"});
            check({cap[4], cap[5]} == 16'h1234 && {cap[6], cap[7]} == seq, {name, ": id and seq echoed"});
            for (j = 0; j < n; j = j + 1) if (cap[8 + j] !== pkt[8 + j]) begin
                $display("ERROR %0s: data byte %0d %h vs %h", name, j, cap[8 + j], pkt[8 + j]); errors = errors + 1; j = n; end
            check(cap_csum_ok(8 + n), {name, ": reply checksum valid"});
            check(echo_tx == tx0 + 1, {name, ": echo_tx counted"});
        end
    end
endtask

task expect_no_tx(input [8*40-1:0] what, input integer cycles);
    reg ok;
    begin wait_tx(cycles, ok); check(!ok, what); end
endtask

// ------------------------------------------------------------------ ping peer
integer reply_delay_us = 700;
task peer_answer(input [31:0] src, input integer delay_us);
    reg [15:0] id, seq; integer n, t0;
    begin
        id = {cap[4], cap[5]}; seq = {cap[6], cap[7]}; n = cap_n - 8;
        t0 = now_us;
        while (now_us < t0 + delay_us) @(posedge clk);
        build(8'd0, id, seq, 0);
        for (t0 = 0; t0 < n; t0 = t0 + 1) pkt[8 + t0] = 8'h00;           // echo the zero payload
        begin : cs reg [15:0] c; pkt[2] = 0; pkt[3] = 0; c = csum16(8 + n); pkt[2] = c[15:8]; pkt[3] = c[7:0]; end
        send_ip(src, LOCAL, 8'd1, 4'd5, 8 + n, 1'b0);
    end
endtask

reg ok;
integer k, b0, rtt;
reg [15:0] seqs [0:7];
initial begin
`ifdef DUMP
    $dumpfile("tb_icmp_engine.vcd"); $dumpvars(0, tb_icmp_engine);
`endif
    repeat (5) @(posedge clk); rst = 0; repeat (5) @(posedge clk);

    echo_case("E1 56 bytes", 56, 16'h0001);
    echo_case("E2 odd 33 bytes", 33, 16'h0002);
    echo_case("E3 zero data", 0, 16'hBEEF);
    echo_case("E1b 1024 bytes", 1024, 16'h0003);

    // E4 bad checksum
    b0 = drop_badsum;
    build(8'd8, 16'h1234, 16'h0004, 20); pkt[3] = pkt[3] ^ 8'h01;
    send_ip(PEER, LOCAL, 8'd1, 4'd5, 28, 1'b0);
    expect_no_tx("E4: no reply to a bad checksum", 3000);
    check(drop_badsum == b0 + 1, "E4: drop_badsum");

    // E5 oversize
    b0 = drop_oversize;
    build(8'd8, 16'h1234, 16'h0005, 1100);
    send_ip(PEER, LOCAL, 8'd1, 4'd5, 1108, 1'b0);
    expect_no_tx("E5: no reply to 1100 data bytes", 3000);
    check(drop_oversize == b0 + 1, "E5: drop_oversize");

    // E6 / E7 / E8 drained without effect
    b0 = echo_rx;
    build(8'd8, 16'h1234, 16'h0006, 8);
    send_ip(PEER, 32'hC0A80199, 8'd1, 4'd5, 16, 1'b0);  expect_no_tx("E6: not our address", 2000);
    send_ip(PEER, LOCAL, 8'd17, 4'd5, 16, 1'b0);       expect_no_tx("E7: UDP is not ICMP", 2000);
    send_ip(PEER, LOCAL, 8'd1, 4'd6, 16, 1'b0);        expect_no_tx("E8: IHL 6 ignored", 2000);
    check(echo_rx == b0, "E6-E8: no echo counted");

    // E9 tuser error on the last byte
    b0 = drop_badsum;
    build(8'd8, 16'h1234, 16'h0009, 8);
    send_ip(PEER, LOCAL, 8'd1, 4'd5, 16, 1'b1);
    expect_no_tx("E9: no reply to an errored frame", 2000);
    check(drop_badsum == b0 + 1, "E9: counted as dropped");

    // E10 second request while the first reply cannot leave
    stall_tx = 1; b0 = drop_busy;
    build(8'd8, 16'h1234, 16'h000A, 16); send_ip(PEER, LOCAL, 8'd1, 4'd5, 24, 1'b0);
    build(8'd8, 16'h1234, 16'h000B, 16); send_ip(PEER, LOCAL, 8'd1, 4'd5, 24, 1'b0);
    repeat (50) @(posedge clk);
    check(drop_busy == b0 + 1, "E10: second request dropped as busy");
    stall_tx = 0;
    wait_tx(5000, ok);
    check(ok && {cap[6], cap[7]} == 16'h000A, "E10: the first reply still goes out intact");
    check(ok && cap_csum_ok(24), "E10: and its checksum is valid");

    // ---------------------------------------------------------- P1..P4 ping client
    ping_target = PEER; ping_size = 32; ping_count = 3; ping_interval_ms = 10; ping_timeout_us = 5000;
    @(posedge clk); ping_go <= 1; @(posedge clk); ping_go <= 0;
    for (k = 0; k < 3; k = k + 1) begin
        wait_tx(200000, ok);
        check(ok, "P1: request sent");
        check(cap_dst == PEER && cap[0] == 8'd8 && cap[1] == 8'd0, "P1: echo request to the target");
        check({cap[4], cap[5]} == 16'h4D52 && {cap[6], cap[7]} == k, "P1: id and seq");
        check(cap_n == 8 + 32 && cap_csum_ok(cap_n), "P1: length and checksum");
        for (b0 = 0; b0 < 32; b0 = b0 + 1) if (cap[8 + b0] != 0) begin $display("ERROR P1: payload not zero"); errors = errors + 1; b0 = 32; end
        seqs[k] = k;
        if (k == 0) begin
            peer_answer(PEER, reply_delay_us);
            peer_answer(PEER, 10);                          // P2 duplicate
        end else if (k == 1) begin
            peer_answer(32'hC0A80163, 100);                 // P3 wrong source: ignored
            peer_answer(PEER, reply_delay_us);
        end else begin
            peer_answer(PEER, 6000);                        // P4 late (timeout 5000 us)
        end
    end
    repeat (100) @(posedge clk);
    check(ping_sent == 3, "P1: three requests sent");
    check(ping_received == 2, "P1: two valid replies");
    check(ping_dup == 1, "P2: one duplicate");
    check(ping_late == 1, "P4: one late reply");
    check(res_count == 2, "P1: two ring entries");
    for (k = 0; k < 2; k = k + 1) begin
        rtt = res_rtt_us;
        check(res_seq == k, "P1: ring seq order");
        // RTT = header acceptance -> reply processed: the modelled delay plus the request's
        // and reply's byte transfer under random backpressure (tens of us at 4 clocks/us)
        check(rtt >= reply_delay_us && rtt <= reply_delay_us + 400, "P1: RTT within the modelled window");
        @(posedge clk); res_pop <= 1; @(posedge clk); res_pop <= 0; @(posedge clk);
    end
    check(res_count == 0, "P6: ring empty after pops");
    while (ping_busy) @(posedge clk);
    check(!ping_busy, "P6: busy clears after the last timeout");

    // P5 zero-size ping
    ping_size = 0; ping_count = 1;
    @(posedge clk); ping_go <= 1; @(posedge clk); ping_go <= 0;
    wait_tx(200000, ok);
    check(ok && cap_n == 8 && cap_csum_ok(8), "P5: zero-size request");
    peer_answer(PEER, 300);
    repeat (100) @(posedge clk);
    check(ping_received == 1 && res_count == 1 && res_seq == 0, "P5: zero-data reply matched (seq is the last byte)");

    if (errors == 0) $display("tb_icmp_engine: all scenarios -> PASS");
    else $display("tb_icmp_engine: %0d errors -> FAIL", errors);
    $finish;
end

initial begin #200_000_000; $display("TIMEOUT -> FAIL"); $finish; end
endmodule
