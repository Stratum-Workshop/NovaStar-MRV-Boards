// MRV308_Rebuild slow-path stream glue. Verilog-2001, core_clk domain.
// STATUS: written offline 2026-12-03. 2026-12-04: synthesizes in HqFPGA 3.0.5 as part of the top; no unit testbench; not on hardware.
//
//   ip_rx_demux2  : non-UDP IPv4 from udp_complete -> ICMP engine (proto 1) / TCP engine (proto 6)
//   ip_tx_arb2    : ICMP engine + TCP engine -> udp_complete IP input, whole packets
//   udp_rx_demux  : UDP from udp_complete -> DHCP client (port 68) / UDP mailbox / dropped
//   udp_tx_arb2   : DHCP client + UDP mailbox -> udp_complete UDP input, whole datagrams
//   cdc_bundle    : multi-bit value crossing by toggle handshake (auto-refreshing snapshot)
//
// Header/payload channels follow verilog-ethernet: a header handshake, then the payload
// stream up to tlast. A packet whose length says it carries no payload is accepted and
// finished at the header (no payload phase is entered). While idle, payload beats that
// arrive with no header pending are drained, so a stray beat can never block the path.
// VERIFY which of the two behaviours ip_eth_rx / udp_ip_rx show for empty payloads.

// ============================================================================ IP RX demux
module ip_rx_demux2 (
    input  wire        clk, rst,
    input  wire        s_hdr_valid,
    output wire        s_hdr_ready,
    input  wire [7:0]  s_protocol,
    input  wire [15:0] s_length,
    input  wire [7:0]  s_tdata,
    input  wire        s_tvalid, s_tlast, s_tuser,
    output wire        s_tready,
    // A: ICMP, B: TCP (header fields are broadcast by the caller)
    output wire        a_hdr_valid, input wire a_hdr_ready,
    output wire        a_tvalid,    input wire a_tready,
    output wire        b_hdr_valid, input wire b_hdr_ready,
    output wire        b_tvalid,    input wire b_tready,
    output reg  [23:0] cnt_other = 0       // other protocols, dropped
);
localparam S_IDLE = 2'd0, S_A = 2'd1, S_B = 2'd2, S_DROP = 2'd3;
reg [1:0] st = S_IDLE;
wire has_pay = (s_length > 16'd20);
wire [1:0] sel = !has_pay ? S_DROP : (s_protocol == 8'd1) ? S_A : (s_protocol == 8'd6) ? S_B : S_DROP;

assign a_hdr_valid = (st == S_IDLE) && s_hdr_valid && (sel == S_A);
assign b_hdr_valid = (st == S_IDLE) && s_hdr_valid && (sel == S_B);
assign s_hdr_ready = (st == S_IDLE) && ((sel == S_A) ? a_hdr_ready : (sel == S_B) ? b_hdr_ready : 1'b1);
assign a_tvalid    = (st == S_A) && s_tvalid;
assign b_tvalid    = (st == S_B) && s_tvalid;
assign s_tready    = (st == S_A) ? a_tready : (st == S_B) ? b_tready :
                     (st == S_DROP) ? 1'b1 : !s_hdr_valid;            // idle: drain strays only

always @(posedge clk) begin
    if (rst) st <= S_IDLE;
    else case (st)
        S_IDLE: if (s_hdr_valid && s_hdr_ready) begin
            if (sel == S_DROP && s_protocol != 8'd1 && s_protocol != 8'd6) cnt_other <= cnt_other + 24'd1;
            st <= has_pay ? sel : S_IDLE;
        end
        default: if (s_tvalid && s_tready && s_tlast) st <= S_IDLE;
    endcase
end
endmodule

// ============================================================================ IP TX arbiter
module ip_tx_arb2 (
    input  wire        clk, rst,
    // A
    input  wire        a_hdr_valid, output wire a_hdr_ready,
    input  wire [15:0] a_length, input wire [7:0] a_protocol, a_ttl,
    input  wire [31:0] a_source_ip, a_dest_ip,
    input  wire [7:0]  a_tdata, input wire a_tvalid, a_tlast, a_tuser, output wire a_tready,
    // B
    input  wire        b_hdr_valid, output wire b_hdr_ready,
    input  wire [15:0] b_length, input wire [7:0] b_protocol, b_ttl,
    input  wire [31:0] b_source_ip, b_dest_ip,
    input  wire [7:0]  b_tdata, input wire b_tvalid, b_tlast, b_tuser, output wire b_tready,
    // out
    output wire        m_hdr_valid, input wire m_hdr_ready,
    output wire [15:0] m_length, output wire [7:0] m_protocol, m_ttl,
    output wire [31:0] m_source_ip, m_dest_ip,
    output wire [7:0]  m_tdata, output wire m_tvalid, m_tlast, m_tuser, input wire m_tready
);
localparam S_IDLE = 2'd0, S_HDR = 2'd1, S_PAY = 2'd2;
reg [1:0] st = S_IDLE;
reg       g = 0;                          // 0 = A, 1 = B
reg       last_g = 1;                     // round robin
wire      pick_b = b_hdr_valid && (!a_hdr_valid || last_g == 1'b0);

assign m_hdr_valid = (st == S_HDR) && (g ? b_hdr_valid : a_hdr_valid);
assign a_hdr_ready = (st == S_HDR) && !g && m_hdr_ready;
assign b_hdr_ready = (st == S_HDR) &&  g && m_hdr_ready;
assign m_length    = g ? b_length    : a_length;
assign m_protocol  = g ? b_protocol  : a_protocol;
assign m_ttl       = g ? b_ttl       : a_ttl;
assign m_source_ip = g ? b_source_ip : a_source_ip;
assign m_dest_ip   = g ? b_dest_ip   : a_dest_ip;
assign m_tdata     = g ? b_tdata : a_tdata;
assign m_tvalid    = (st == S_PAY) && (g ? b_tvalid : a_tvalid);
assign m_tlast     = g ? b_tlast : a_tlast;
assign m_tuser     = g ? b_tuser : a_tuser;
assign a_tready    = (st == S_PAY) && !g && m_tready;
assign b_tready    = (st == S_PAY) &&  g && m_tready;

always @(posedge clk) begin
    if (rst) st <= S_IDLE;
    else case (st)
        S_IDLE: if (a_hdr_valid || b_hdr_valid) begin g <= pick_b; st <= S_HDR; end
        S_HDR:  if (m_hdr_valid && m_hdr_ready) begin st <= S_PAY; last_g <= g; end
        default: if (m_tvalid && m_tready && m_tlast) st <= S_IDLE;
    endcase
end
endmodule

// ============================================================================ UDP RX demux
module udp_rx_demux (
    input  wire        clk, rst,
    input  wire [15:0] mbx_port_a, mbx_port_b,   // 0 = unused
    input  wire        mbx_can_accept,
    input  wire        s_hdr_valid, output wire s_hdr_ready,
    input  wire [15:0] s_dest_port, s_length,
    input  wire [7:0]  s_tdata, input wire s_tvalid, s_tlast, s_tuser, output wire s_tready,
    output wire        d_hdr_valid, input wire d_hdr_ready,     // DHCP client
    output wire        d_tvalid,    input wire d_tready,
    output wire        x_hdr_valid, input wire x_hdr_ready,     // mailbox
    output wire        x_tvalid,    input wire x_tready,
    output reg  [23:0] cnt_rx = 0,
    output reg  [23:0] cnt_noport = 0,
    output reg  [23:0] cnt_mbx_drop = 0
);
localparam S_IDLE = 2'd0, S_D = 2'd1, S_X = 2'd2, S_DROP = 2'd3;
reg [1:0] st = S_IDLE;
wire has_pay = (s_length > 16'd8);
wire is_mbx  = (mbx_port_a != 0 && s_dest_port == mbx_port_a) || (mbx_port_b != 0 && s_dest_port == mbx_port_b);
wire [1:0] sel = !has_pay ? S_DROP : (s_dest_port == 16'd68) ? S_D :
                 (is_mbx && mbx_can_accept) ? S_X : S_DROP;

assign d_hdr_valid = (st == S_IDLE) && s_hdr_valid && (sel == S_D);
assign x_hdr_valid = (st == S_IDLE) && s_hdr_valid && (sel == S_X);
assign s_hdr_ready = (st == S_IDLE) && ((sel == S_D) ? d_hdr_ready : (sel == S_X) ? x_hdr_ready : 1'b1);
assign d_tvalid    = (st == S_D) && s_tvalid;
assign x_tvalid    = (st == S_X) && s_tvalid;
assign s_tready    = (st == S_D) ? d_tready : (st == S_X) ? x_tready :
                     (st == S_DROP) ? 1'b1 : !s_hdr_valid;

always @(posedge clk) begin
    if (rst) st <= S_IDLE;
    else case (st)
        S_IDLE: if (s_hdr_valid && s_hdr_ready) begin
            cnt_rx <= cnt_rx + 24'd1;
            if (sel == S_DROP) begin
                if (is_mbx) cnt_mbx_drop <= cnt_mbx_drop + 24'd1;
                else if (s_dest_port != 16'd68) cnt_noport <= cnt_noport + 24'd1;
            end
            st <= has_pay ? sel : S_IDLE;
        end
        default: if (s_tvalid && s_tready && s_tlast) st <= S_IDLE;
    endcase
end
endmodule

// ============================================================================ UDP TX arbiter
module udp_tx_arb2 (
    input  wire        clk, rst,
    input  wire        a_hdr_valid, output wire a_hdr_ready,
    input  wire [31:0] a_source_ip, a_dest_ip,
    input  wire [15:0] a_source_port, a_dest_port, a_length,
    input  wire [7:0]  a_tdata, input wire a_tvalid, a_tlast, output wire a_tready,
    input  wire        b_hdr_valid, output wire b_hdr_ready,
    input  wire [31:0] b_source_ip, b_dest_ip,
    input  wire [15:0] b_source_port, b_dest_port, b_length,
    input  wire [7:0]  b_tdata, input wire b_tvalid, b_tlast, output wire b_tready,
    output wire        m_hdr_valid, input wire m_hdr_ready,
    output wire [31:0] m_source_ip, m_dest_ip,
    output wire [15:0] m_source_port, m_dest_port, m_length,
    output wire [7:0]  m_tdata, output wire m_tvalid, m_tlast, input wire m_tready
);
localparam S_IDLE = 2'd0, S_HDR = 2'd1, S_PAY = 2'd2;
reg [1:0] st = S_IDLE;
reg       g = 0, last_g = 1;
wire      pick_b = b_hdr_valid && (!a_hdr_valid || last_g == 1'b0);

assign m_hdr_valid   = (st == S_HDR) && (g ? b_hdr_valid : a_hdr_valid);
assign a_hdr_ready   = (st == S_HDR) && !g && m_hdr_ready;
assign b_hdr_ready   = (st == S_HDR) &&  g && m_hdr_ready;
assign m_source_ip   = g ? b_source_ip   : a_source_ip;
assign m_dest_ip     = g ? b_dest_ip     : a_dest_ip;
assign m_source_port = g ? b_source_port : a_source_port;
assign m_dest_port   = g ? b_dest_port   : a_dest_port;
assign m_length      = g ? b_length      : a_length;
assign m_tdata       = g ? b_tdata : a_tdata;
assign m_tvalid      = (st == S_PAY) && (g ? b_tvalid : a_tvalid);
assign m_tlast       = g ? b_tlast : a_tlast;
assign a_tready      = (st == S_PAY) && !g && m_tready;
assign b_tready      = (st == S_PAY) &&  g && m_tready;

always @(posedge clk) begin
    if (rst) st <= S_IDLE;
    else case (st)
        S_IDLE: if (a_hdr_valid || b_hdr_valid) begin g <= pick_b; st <= S_HDR; end
        S_HDR:  if (m_hdr_valid && m_hdr_ready) begin st <= S_PAY; last_g <= g; end
        default: if (m_tvalid && m_tready && m_tlast) st <= S_IDLE;
    endcase
end
endmodule

// ============================================================================ CDC bundle
// The source side copies s_data into a hold register and toggles req; the destination copies
// the hold register once it sees the toggle and acknowledges. The next copy starts only after
// the acknowledge returns, so the hold register is stable whenever it is sampled. Result: a
// coherent snapshot refreshed every ~6 cycles of the slower clock. Constrain hold -> m_data as
// a false path / max-delay; req/ack pass through two-flop synchronisers.
module cdc_bundle #(parameter W = 32) (
    input  wire         s_clk,
    input  wire [W-1:0] s_data,
    input  wire         m_clk,
    output reg  [W-1:0] m_data = 0
);
reg  [W-1:0] hold = 0;
reg          req = 0, ack = 0;
reg  [1:0]   ack_s = 0, req_s = 0;
always @(posedge s_clk) begin
    ack_s <= {ack_s[0], ack};
    if (ack_s[1] == req) begin hold <= s_data; req <= ~req; end
end
always @(posedge m_clk) begin
    req_s <= {req_s[0], req};
    if (req_s[1] != ack) begin m_data <= hold; ack <= req_s[1]; end
end
endmodule

// Snapshot crossing with ONE copy (2026-12-05): m_clk requests a new sample only while
// m_refresh = 1; s_clk captures s_data into hold and acknowledges. m_data is hold itself, read
// in m_clk as a stable multicycle value: it cannot change while m_refresh = 0 (plus the few
// cycles of a request already in flight). The top drives m_refresh from the idle SPI chip
// select, so a GD32 transaction always reads one consistent sample.
module cdc_snap #(parameter W = 32) (
    input  wire         s_clk,
    input  wire [W-1:0] s_data,
    input  wire         m_clk,
    input  wire         m_refresh,
    output reg  [W-1:0] m_data = 0
);
reg       req = 0, ack = 0;
reg [1:0] ack_s = 0, req_s = 0;
always @(posedge m_clk) begin
    ack_s <= {ack_s[0], ack};
    if (m_refresh && ack_s[1] == req) req <= ~req;
end
always @(posedge s_clk) begin
    req_s <= {req_s[0], req};
    if (req_s[1] != ack) begin m_data <= s_data; ack <= req_s[1]; end
end
endmodule

// ============================================================================ statistics bank
// LE cut 2026-12-05 #2 (docs/01 §8.7): the counters and status words of one clock domain live in
// distributed RAM (16 x 40 bit, RAM16X4D) instead of flip-flops, and a second RAM is the view
// that another clock domain reads asynchronously (it replaces the hold registers of the
// toggle-handshake snapshots).
//   * word k with CNT[k] = 1 is a counter: ev[k] adds 1, or for k = A0/A1/A2 the 16-bit amount
//     given with the event (amt0/1/2); clr zeroes the CLRM words, rst all counter words. An
//     event in the same cycle as clr, or later, is counted after the clear.
//   * word k with CNT[k] = 0 is a direct word: the view takes dir[40k +: 40] when it copies k.
// One operation per cycle in two stages (A: pick, B: read-modify-write or copy). Pending updates
// go first, lowest word first; a free cycle copies the next word (round robin over 0..N-1) into
// the view, but only while refresh = 1, so the view is constant while refresh = 0 (apart from
// the copy already picked, two cycles). The view is NOT one atomic sample: its words are copied
// one at a time, at most about N cycles apart; each word is consistent (40-bit counters need no
// carry between words).
// ASSUMPTION: a counter word gets at most one event per N + 2 cycles (here: one per Ethernet
// frame per word); a second event while the first is still pending would be lost. After clr/rst
// the adds wait for the 16-cycle clear sweep, so this also holds around a clear (rare: host
// command or reset).
module stat_bank #(
    parameter N = 16,                           // words 0..N-1 are copied to the view
    parameter [15:0] CNT  = 16'h0000,
    parameter [15:0] CLRM = 16'h0000,
    parameter [3:0]  A0 = 4'd15,
    parameter [3:0]  A1 = 4'd15,
    parameter [3:0]  A2 = 4'd15
)(
    input  wire             clk,
    input  wire             rst,
    input  wire             clr,
    input  wire [15:0]      ev,
    input  wire [15:0]      amt0, amt1, amt2,
    input  wire [16*40-1:0] dir,
    input  wire             refresh,            // any clock domain; synchronised here
    input  wire [3:0]       raddr,              // reader's domain, asynchronous read
    output wire [39:0]      rdata
);
localparam [1:0] OP_NONE = 2'd0, OP_ADD = 2'd1, OP_CLR = 2'd2, OP_COPY = 2'd3;
reg  [39:0] live [0:15];
reg  [39:0] view [0:15];
reg  [15:0] pend = 0;
reg         sweeping = 1'b0;                    // clear sweep over words 0..15 after clr/rst
reg  [3:0]  sw_ix = 0;
reg  [15:0] sw_mask = 0;
reg  [15:0] a0 = 0, a1 = 0, a2 = 0;
reg  [1:0]  ref_s = 0;
reg  [3:0]  cp = 0;
reg  [1:0]  op = OP_NONE;                       // stage B operation
reg  [3:0]  ix = 0;
reg  [15:0] amt = 0;

// Timing closure 2026-12-05: the lowest pending add is isolated with pend & -pend (a carry chain)
// instead of an index encoder feeding back into pend. Round 3: clears no longer compete with adds
// in that priority logic (it was the critical path): clr/rst start a sweep that clears the masked
// words in index order, one per cycle, and adds wait until the sweep ends, so every add pending on
// a word being cleared still follows its clear.
wire        add_go   = !sweeping && (pend != 16'd0);
wire [15:0] pick_bit = pend & (~pend + 16'd1);     // one-hot lowest set bit (0 if none)
reg  [3:0]  pick;
integer     k;
always @* begin
    pick = 4'd0;
    for (k = 0; k < 16; k = k + 1) if (pick_bit[k]) pick = k;        // one-hot: one k at most
end
wire [39:0] cur      = live[ix];

always @(posedge clk) begin
    ref_s <= {ref_s[0], refresh};
    if (ev[A0]) a0 <= amt0;
    if (ev[A1]) a1 <= amt1;
    if (ev[A2]) a2 <= amt2;
    // stage A: pick
    op <= OP_NONE;
    if (sweeping) begin
        if (sw_mask[sw_ix]) begin ix <= sw_ix; op <= OP_CLR; end
    end else if (add_go) begin
        ix  <= pick;
        op  <= OP_ADD;
        amt <= pick_bit[A0] ? a0 : pick_bit[A1] ? a1 : pick_bit[A2] ? a2 : 16'd1;
    end else if (ref_s[1]) begin
        ix <= cp; op <= OP_COPY;
        cp <= (cp == N - 1) ? 4'd0 : cp + 4'd1;
    end
    pend <= (pend & ~(add_go ? pick_bit : 16'd0) & ~(clr ? CLRM : 16'd0) & ~(rst ? CNT : 16'd0)) | (ev & CNT);
    if (clr || rst) begin                       // (re)start the sweep at word 0
        sweeping <= 1'b1; sw_ix <= 4'd0;
        sw_mask  <= sw_mask | (clr ? CLRM : 16'd0) | (rst ? CNT : 16'd0);
    end else if (sweeping) begin
        sw_ix <= sw_ix + 4'd1;
        if (sw_ix == 4'd15) begin sweeping <= 1'b0; sw_mask <= 16'd0; end
    end
    // stage B: read-modify-write of the live RAM, or copy into the view
    if (op == OP_ADD || op == OP_CLR) live[ix] <= (op == OP_CLR) ? 40'd0 : cur + {24'd0, amt};
    if (op == OP_COPY) view[ix] <= CNT[ix] ? cur : dir[ix * 40 +: 40];
end
assign rdata = view[raddr];
endmodule