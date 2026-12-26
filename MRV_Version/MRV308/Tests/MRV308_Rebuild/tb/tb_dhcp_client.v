// MRV308_Rebuild - directed testbench for rtl/dhcp_client.v (Icarus, -g2005).
// STATUS: written offline 2026-12-03; 2026-12-04 PASS in Icarus Verilog 13.0.
//
// CLK_HZ is set to 10 000, so 1 s = 10 000 cycles and lease, T1/T2 and backoff timers run
// at real-time ratios in a short simulation. A DHCP server model parses every BOOTP message
// the client sends (fixed 308-byte payload) and answers per scenario.
// Scenarios (test plan N-1..N-6 in simulation):
//   A DISCOVER content (option 12 "MRV308_Rebuild", 61, 55, broadcast) -> OFFER -> REQUEST
//     (SELECTING: 50 + 54, same xid) -> ACK -> BOUND with mask/gw/DNS/NTP and T1/T2
//   B three renewals at T1: unicast REQUEST to the server, ciaddr set, no 50/54, new xid
//   C server silent at T1 -> REBINDING at T2: broadcast REQUEST with ciaddr -> ACK
//   D server silent -> address dropped at lease expiry -> DISCOVER again
//   E NAK in REQUESTING -> INIT -> DISCOVER
//   F ACK with wrong xid / wrong chaddr / rx_user, and a non-DHCP datagram: ignored
//   G link down/up with a valid lease -> INIT-REBOOT REQUEST (50, no 54, ciaddr 0) -> ACK
//   H no server: DISCOVER backoff 4,4,8,16,32,64,64.. s (+0..1.023 s jitter); static
//     fallback (addr_source 2, static address) when enabled; DHCP keeps trying and wins
//   I static_only: no DHCP traffic, static address
`timescale 1ns/1ps
module tb_dhcp_client;

localparam CLK_HZ = 10000;
localparam integer SEC = CLK_HZ;              // cycles per second
reg clk = 0;
always #5 clk = ~clk;
reg rst = 1;
integer cyc = 0;
always @(posedge clk) cyc <= cyc + 1;

localparam [47:0] MAC  = 48'h02_5A_3C_11_9E_07;
localparam [31:0] SRV  = 32'hC0A80101, YI = 32'hC0A80139, GW = 32'hC0A801FE,
                  DNS  = 32'hC0A80102, NTP = 32'hC0A80103, MASK = 32'hFFFFFF00,
                  STATIC_IP = 32'hC0A801F0;

reg link_up = 0, static_enable = 0, static_only = 0;
reg        rx_hdr_valid = 0; wire rx_hdr_ready;
reg [31:0] rx_source_ip = 0, rx_dest_ip = 0;
reg [15:0] rx_source_port = 0, rx_dest_port = 0, rx_length = 0;
reg [7:0]  rx_data = 0; reg rx_valid = 0, rx_last = 0, rx_user = 0; wire rx_ready;
wire       tx_hdr_valid; reg tx_hdr_ready = 0;
wire [31:0] tx_source_ip, tx_dest_ip; wire [15:0] tx_source_port, tx_dest_port, tx_length;
wire [7:0] tx_data; wire tx_valid, tx_last; reg tx_ready = 0;
wire [2:0] state; wire [1:0] addr_source;
wire [31:0] local_ip, subnet_mask, gateway_ip, dns_ip, ntp_ip, server_ip, lease_seconds, lease_left, t1_left, t2_left;
wire [23:0] discover_tx, offer_rx, request_tx, ack_rx, nak_rx, bad_rx;

dhcp_client #(.CLK_HZ(CLK_HZ)) dut (
    .clk(clk), .rst(rst), .mac(MAC), .xid_seed(32'h1234_5600), .link_up(link_up),
    .static_enable(static_enable), .static_only(static_only),
    .static_ip(STATIC_IP), .static_mask(MASK), .static_gw(GW),
    .rx_hdr_valid(rx_hdr_valid), .rx_hdr_ready(rx_hdr_ready), .rx_source_ip(rx_source_ip), .rx_dest_ip(rx_dest_ip),
    .rx_source_port(rx_source_port), .rx_dest_port(rx_dest_port), .rx_length(rx_length),
    .rx_data(rx_data), .rx_valid(rx_valid), .rx_last(rx_last), .rx_user(rx_user), .rx_ready(rx_ready),
    .tx_hdr_valid(tx_hdr_valid), .tx_hdr_ready(tx_hdr_ready), .tx_source_ip(tx_source_ip), .tx_dest_ip(tx_dest_ip),
    .tx_source_port(tx_source_port), .tx_dest_port(tx_dest_port), .tx_length(tx_length),
    .tx_data(tx_data), .tx_valid(tx_valid), .tx_last(tx_last), .tx_ready(tx_ready),
    .state(state), .addr_source(addr_source), .local_ip(local_ip), .subnet_mask(subnet_mask), .gateway_ip(gateway_ip),
    .dns_ip(dns_ip), .ntp_ip(ntp_ip), .server_ip(server_ip), .lease_seconds(lease_seconds), .lease_left(lease_left),
    .t1_left(t1_left), .t2_left(t2_left), .discover_tx(discover_tx), .offer_rx(offer_rx), .request_tx(request_tx),
    .ack_rx(ack_rx), .nak_rx(nak_rx), .bad_rx(bad_rx));

integer errors = 0;
task check(input cond, input [8*72-1:0] what);
    begin if (!cond) begin $display("ERROR %0s (t=%0d s)", what, cyc / SEC); errors = errors + 1; end end
endtask

// ------------------------------------------------------------------ TX capture + parse
reg [7:0]  txb [0:511];
integer    txn = 0, n_msgs = 0, last_tx_cyc = 0;
reg        tx_done = 0;
reg [31:0] c_src, c_dst; reg [15:0] c_sport, c_dport, c_len;
// parsed
reg [7:0]  p_type; reg [31:0] p_xid, p_ciaddr, p_o50, p_o54; reg p_has50, p_has54, p_bcast;
reg [47:0] p_chaddr; reg [8*32-1:0] p_host; integer p_hostlen; reg p_o61_ok, p_o55_ok, p_cookie_ok;
always @(posedge clk) begin
    tx_hdr_ready <= ($random % 4 != 0);
    tx_ready     <= ($random % 4 != 0);
    if (tx_hdr_valid && tx_hdr_ready) begin
        txn = 0; c_src <= tx_source_ip; c_dst <= tx_dest_ip; c_sport <= tx_source_port; c_dport <= tx_dest_port; c_len <= tx_length;
    end
    if (tx_valid && tx_ready) begin
        txb[txn] = tx_data; txn = txn + 1;
        if (tx_last) begin tx_done <= 1; n_msgs = n_msgs + 1; last_tx_cyc = cyc; end
    end
end

task parse_tx;
    integer i, code, len, j; reg [15:0] prl;
    begin
        p_xid = {txb[4], txb[5], txb[6], txb[7]}; p_ciaddr = {txb[12], txb[13], txb[14], txb[15]};
        p_bcast = txb[10][7];
        p_chaddr = {txb[28], txb[29], txb[30], txb[31], txb[32], txb[33]};
        p_cookie_ok = {txb[236], txb[237], txb[238], txb[239]} == 32'h63825363 && txb[0] == 1 && txb[1] == 1 && txb[2] == 6;
        p_type = 0; p_has50 = 0; p_has54 = 0; p_o61_ok = 0; p_o55_ok = 0; p_host = 0; p_hostlen = 0; prl = 0;
        i = 240;
        while (i < txn && txb[i] != 8'd255) begin
            code = txb[i];
            if (code == 0) i = i + 1;
            else begin
                len = txb[i + 1];
                case (code)
                    53: p_type = txb[i + 2];
                    50: begin p_has50 = 1; p_o50 = {txb[i + 2], txb[i + 3], txb[i + 4], txb[i + 5]}; end
                    54: begin p_has54 = 1; p_o54 = {txb[i + 2], txb[i + 3], txb[i + 4], txb[i + 5]}; end
                    12: begin p_hostlen = len; for (j = 0; j < len; j = j + 1) p_host = {p_host[8*31-1:0], txb[i + 2 + j]}; end
                    61: p_o61_ok = len == 7 && txb[i + 2] == 1 && {txb[i + 3], txb[i + 4], txb[i + 5], txb[i + 6], txb[i + 7], txb[i + 8]} == MAC;
                    55: begin
                        for (j = 0; j < len; j = j + 1) case (txb[i + 2 + j])
                            1: prl[0] = 1; 3: prl[1] = 1; 6: prl[2] = 1; 42: prl[3] = 1; 51: prl[4] = 1; 58: prl[5] = 1; 59: prl[6] = 1;
                            default: ;
                        endcase
                        p_o55_ok = (prl[6:0] == 7'h7F);
                    end
                    default: ;
                endcase
                i = i + 2 + len;
            end
        end
    end
endtask

// waits for the next client message, at most max_s seconds; returns 0 on timeout
task next_tx(input integer max_s, output got);
    integer limit;
    begin
        got = 0; limit = cyc + max_s * SEC;
        while (!tx_done && cyc < limit) @(posedge clk);
        if (tx_done) begin
            @(negedge clk); tx_done = 0; got = 1; parse_tx;
            check(c_sport == 68 && c_dport == 67, "UDP ports 68 -> 67");
            check(c_len == 316 && txn == 308, "UDP length 316, BOOTP 308 bytes");
            check(p_cookie_ok && p_chaddr == MAC, "BOOTP op/htype/hlen/cookie/chaddr");
            check(p_hostlen == 14 && p_host[8*14-1:0] == "MRV308_Rebuild", "option 12 host name MRV308_Rebuild (NET-06)");
            check(p_o61_ok, "option 61 client id 01+MAC");
            check(p_o55_ok, "option 55 requests 1,3,6,42,51,58,59");
        end
    end
endtask

// ------------------------------------------------------------------ server replies
reg [7:0] rxb [0:511];
integer   rxn;
task put32(input integer at, input [31:0] v);
    begin rxb[at] = v[31:24]; rxb[at + 1] = v[23:16]; rxb[at + 2] = v[15:8]; rxb[at + 3] = v[7:0]; end
endtask
task opt32(input [7:0] code, input [31:0] v); begin rxb[rxn] = code; rxb[rxn + 1] = 4; put32(rxn + 2, v); rxn = rxn + 6; end endtask
// type 2 OFFER / 5 ACK / 6 NAK
task build_reply(input [7:0] typ, input [31:0] xid, input [47:0] chaddr, input [31:0] yi, input [31:0] lease, input [31:0] t1, input [31:0] t2);
    integer i;
    begin
        for (i = 0; i < 300; i = i + 1) rxb[i] = 0;
        rxb[0] = 2; rxb[1] = 1; rxb[2] = 6; put32(4, xid); put32(16, (typ == 6) ? 32'd0 : yi);
        rxb[28] = chaddr[47:40]; rxb[29] = chaddr[39:32]; rxb[30] = chaddr[31:24];
        rxb[31] = chaddr[23:16]; rxb[32] = chaddr[15:8]; rxb[33] = chaddr[7:0];
        put32(236, 32'h63825363);
        rxn = 240;
        rxb[rxn] = 53; rxb[rxn + 1] = 1; rxb[rxn + 2] = typ; rxn = rxn + 3;
        opt32(54, SRV);
        if (typ != 6) begin
            opt32(51, lease); opt32(1, MASK); opt32(3, GW);
            rxb[rxn] = 6; rxb[rxn + 1] = 8; put32(rxn + 2, DNS); put32(rxn + 6, 32'h08080808); rxn = rxn + 10;   // two DNS servers
            opt32(42, NTP);
            if (t1) opt32(58, t1);
            if (t2) opt32(59, t2);
        end
        rxb[rxn] = 255; rxn = 300;
    end
endtask
task send_udp(input [15:0] sport, input [15:0] dport, input err);
    integer j;
    begin
        @(negedge clk);
        rx_source_ip = SRV; rx_dest_ip = 32'hFFFFFFFF; rx_source_port = sport; rx_dest_port = dport; rx_length = 8 + rxn;
        rx_hdr_valid = 1;
        while (!rx_hdr_ready) @(negedge clk);
        @(negedge clk); rx_hdr_valid = 0;
        for (j = 0; j < rxn; j = j + 1) begin
            rx_data = rxb[j]; rx_valid = 1; rx_last = (j == rxn - 1); rx_user = err && (j == rxn - 1);
            while (!rx_ready) @(negedge clk);
            @(negedge clk);
        end
        rx_valid = 0; rx_last = 0; rx_user = 0;
        repeat (3) @(negedge clk);
    end
endtask
task reply(input [7:0] typ, input [31:0] lease);
    begin build_reply(typ, p_xid, MAC, YI, lease, 0, 0); send_udp(67, 68, 0); end
endtask

// a full DISCOVER -> OFFER -> REQUEST -> ACK exchange; the DISCOVER is already parsed
task do_bind(input integer lease);
    reg got; reg [31:0] dxid;
    begin
        check(p_type == 1, "DISCOVER message type");
        check(c_dst == 32'hFFFFFFFF && c_src == 0 && p_bcast && p_ciaddr == 0 && !p_has50 && !p_has54, "DISCOVER broadcast, no 50/54");
        dxid = p_xid;
        reply(8'd2, lease);
        next_tx(3, got);
        check(got && p_type == 3, "REQUEST after OFFER");
        check(p_xid == dxid, "SELECTING REQUEST keeps the DISCOVER xid");
        check(p_has50 && p_o50 == YI && p_has54 && p_o54 == SRV && p_ciaddr == 0 && c_dst == 32'hFFFFFFFF, "SELECTING REQUEST: 50=offered, 54=server, broadcast");
        reply(8'd5, lease);
        repeat (20) @(posedge clk);
        check(state == 3'd3 && addr_source == 2'd1 && local_ip == YI, "BOUND with the leased address");
    end
endtask

reg got;
integer k, t_ack, t, prev_xid, intervals [0:15], ni, t_static, t_h0;
initial begin
`ifdef DUMP
    $dumpfile("tb_dhcp_client.vcd"); $dumpvars(0, tb_dhcp_client);
`endif
    repeat (5) @(posedge clk); rst = 0; link_up = 1;

    // ---------------------------------------------------------- A
    next_tx(2, got);
    check(got, "A: DISCOVER within 2 s of link up");
    do_bind(20);
    t_ack = cyc;
    check(subnet_mask == MASK && gateway_ip == GW && dns_ip == DNS && ntp_ip == NTP && server_ip == SRV, "A: mask, gateway, first DNS, NTP, server");
    check(lease_seconds == 20 && t1_left == 10 && t2_left == 18, "A: lease 20 s, T1 = 10 s, T2 = 0.875 lease");
    check(offer_rx == 1 && ack_rx == 1 && discover_tx >= 1 && request_tx == 1, "A: counters");

    // ---------------------------------------------------------- B three renewals
    for (k = 0; k < 3; k = k + 1) begin
        prev_xid = p_xid;
        next_tx(15, got);
        t = (cyc - t_ack) / (SEC / 10);                      // tenths of a second
        check(got && p_type == 3 && state == 3'd4, "B: REQUEST in RENEWING");
        check(t >= 89 && t <= 105, "B: renewal at T1 (10 s; the 1 s tick phase makes it 9..10 s)");
        check(p_ciaddr == YI && c_src == YI && c_dst == SRV && !p_bcast && !p_has50 && !p_has54, "B: unicast, ciaddr set, no 50/54");
        check(p_xid != prev_xid, "B: new xid per renewal");
        reply(8'd5, 20); t_ack = cyc;
        repeat (20) @(posedge clk);
        check(state == 3'd3 && lease_left >= 19 && local_ip == YI, "B: BOUND again, lease restarted, same address");
    end

    // ---------------------------------------------------------- C rebinding
    next_tx(15, got);                                        // RENEWING request: no answer
    check(got && state == 3'd4, "C: RENEWING request at T1");
    next_tx(15, got);
    t = (cyc - t_ack) / (SEC / 10);
    check(got && state == 3'd5 && p_type == 3, "C: REQUEST in REBINDING");
    check(t >= 169 && t <= 185, "C: rebinding at T2 (18 s, tick phase: 17..18 s)");
    check(c_dst == 32'hFFFFFFFF && p_ciaddr == YI && !p_has54, "C: broadcast with ciaddr");
    reply(8'd5, 20); t_ack = cyc;
    repeat (20) @(posedge clk);
    check(state == 3'd3, "C: BOUND after the rebinding ACK");

    // ---------------------------------------------------------- D expiry
    while (state != 3'd0 && cyc - t_ack < 25 * SEC) begin
        if (tx_done) begin @(negedge clk); tx_done = 0; end   // ignore renew/rebind requests
        @(posedge clk);
    end
    t = (cyc - t_ack) / (SEC / 10);
    check(state == 3'd0 && local_ip == 0 && addr_source == 2'd0, "D: address dropped at expiry");
    check(t >= 189 && t <= 202, "D: at the 20 s lease end (tick phase: 19..20 s)");
    next_tx(3, got);
    check(got && p_type == 1, "D: DISCOVER after expiry");

    // ---------------------------------------------------------- E NAK
    reply(8'd2, 20);
    next_tx(3, got);
    check(got && p_type == 3, "E: REQUEST after OFFER");
    k = nak_rx;
    reply(8'd6, 0);
    repeat (20) @(posedge clk);
    check(nak_rx == k + 1 && state == 3'd0 && local_ip == 0, "E: NAK -> INIT, no address");
    next_tx(3, got);
    check(got && p_type == 1, "E: DISCOVER after NAK");

    // ---------------------------------------------------------- F bad replies
    reply(8'd2, 20);
    next_tx(3, got);
    check(got && p_type == 3 && state == 3'd2, "F: REQUESTING");
    k = bad_rx;
    build_reply(8'd5, p_xid ^ 32'h1, MAC, YI, 20, 0, 0); send_udp(67, 68, 0);              // wrong xid
    build_reply(8'd5, p_xid, MAC ^ 48'h1, YI, 20, 0, 0); send_udp(67, 68, 0);             // wrong chaddr
    build_reply(8'd5, p_xid, MAC, YI, 20, 0, 0);         send_udp(67, 68, 1);             // rx_user error
    check(bad_rx == k + 3 && state == 3'd2 && ack_rx == 5, "F: three bad ACKs counted and ignored");
    k = bad_rx;
    build_reply(8'd5, p_xid, MAC, YI, 20, 0, 0); send_udp(1234, 68, 0);                   // not from port 67
    check(bad_rx == k && state == 3'd2, "F: non-DHCP datagram drained without effect");
    build_reply(8'd5, p_xid, MAC, YI, 20, 30, 35); send_udp(67, 68, 0);                   // T1/T2 options: invalid
    repeat (20) @(posedge clk);
    check(state == 3'd3 && t1_left == 10 && t2_left == 18, "F: ACK accepted; T1/T2 >= lease are ignored");
    t_ack = cyc;

    // ---------------------------------------------------------- G link loss with a valid lease
    repeat (2 * SEC) @(posedge clk);
    @(negedge clk); tx_done = 0;                             // nothing stale may be taken for the INIT-REBOOT
    link_up = 0; repeat (SEC / 2) @(posedge clk); link_up = 1; t = cyc;
    next_tx(2, got);
    check(got && p_type == 3 && state == 3'd6, "G: INIT-REBOOT REQUEST after link return");
    check(p_has50 && p_o50 == YI && !p_has54 && p_ciaddr == 0 && c_dst == 32'hFFFFFFFF, "G: option 50 = lease, no 54, ciaddr 0, broadcast");
    check(last_tx_cyc - t < SEC / 5, "G: sent within 200 ms of link up (N-5: within 1 s)");
    reply(8'd5, 20);
    repeat (20) @(posedge clk);
    check(state == 3'd3 && local_ip == YI, "G: BOUND after INIT-REBOOT");

    // ---------------------------------------------------------- H backoff and static fallback
    static_enable = 1;
    rst = 1; repeat (5) @(posedge clk); rst = 0;
    next_tx(2, got);
    t = cyc; t_h0 = cyc; ni = 0; t_static = 0;
    while (ni < 9) begin
        while (!tx_done && cyc - t < 70 * SEC) begin
            if (addr_source == 2'd2 && t_static == 0) t_static = cyc;
            @(posedge clk);
        end
        if (!tx_done) ni = 99;
        else begin @(negedge clk); tx_done = 0; parse_tx; intervals[ni] = cyc - t; t = cyc; ni = ni + 1; end
    end
    check(ni == 9, "H: DISCOVER retransmissions continue");
    for (k = 0; k < 9 && k < ni; k = k + 1) begin : iv
        integer base; base = (k == 0) ? 4 : (k < 5) ? (4 << (k - 1)) : 64;
        $display("H: DISCOVER interval %0d = %0d.%0d s (base %0d s)", k, intervals[k] / SEC, (intervals[k] % SEC) / (SEC / 10), base);
        check(intervals[k] >= base * SEC && intervals[k] <= base * SEC + (SEC * 12) / 10, "H: backoff interval = base + 0..1.023 s jitter (+TX time)");
    end
    $display("H: static fallback %0d s after the first DISCOVER", (t_static - t_h0) / SEC);
    check(t_static != 0 && addr_source == 2'd2 && local_ip == STATIC_IP, "H: static fallback active with the static address");
    check(t_static - t_h0 >= 192 * SEC && t_static - t_h0 <= 200 * SEC, "H: fallback at 192 s + jitter (~3.2 min, N-6)");
    next_tx(70, got);
    reply(8'd2, 20);
    next_tx(3, got);
    reply(8'd5, 20);
    repeat (20) @(posedge clk);
    check(state == 3'd3 && addr_source == 2'd1 && local_ip == YI, "H: DHCP replaces the static fallback when a server answers");

    // ---------------------------------------------------------- I static only
    static_only = 1;
    rst = 1; repeat (5) @(posedge clk); rst = 0;
    k = n_msgs;
    repeat (10 * SEC) @(posedge clk);
    check(state == 3'd7 && addr_source == 2'd2 && local_ip == STATIC_IP && n_msgs == k, "I: static only, no DHCP traffic");

    if (errors == 0) $display("tb_dhcp_client: all scenarios -> PASS");
    else $display("tb_dhcp_client: %0d errors -> FAIL", errors);
    $finish;
end

initial begin #(64'd1_000_000_000); $display("TIMEOUT -> FAIL"); $finish; end
endmodule
