// MRV308_Rebuild UDP mailbox for the GD32 (docs/03 §2.6): NTP client and iperf3 UDP connect.
// Verilog-2001, core_clk domain.
// STATUS: written offline 2026-12-03. 2026-12-04: synthesizes in HqFPGA 3.0.5 as part of the top; no unit testbench; not on hardware.
//
// RX: one datagram (payload <= 512 B) is held until the GD32 releases it (RX_DONE, or by
//     popping the last byte). While it is held, udp_rx_demux sees mbx_can_accept = 0 and
//     drops further datagrams for the mailbox ports (counted there).
// TX: the GD32 writes peer IP/port and local port, pushes the payload (<= 512 B), then
//     TX_GO. The datagram is sent with UDP checksum 0 (legal for IPv4). Pushes while a
//     datagram is being sent are ignored; TX_GO with no payload is ignored.
module udp_mailbox (
    input  wire        clk, rst,
    input  wire [31:0] local_ip,
    // RX from udp_rx_demux
    input  wire        s_hdr_valid, output wire s_hdr_ready,
    input  wire [31:0] s_source_ip,
    input  wire [15:0] s_source_port, s_dest_port, s_length,
    input  wire [7:0]  s_tdata, input wire s_tvalid, s_tlast, s_tuser, output wire s_tready,
    output wire        can_accept,
    // RX to the GD32
    output reg         rx_full = 0,
    output reg  [31:0] rx_peer_ip = 0,
    output reg  [15:0] rx_peer_port = 0, rx_local_port = 0, rx_len = 0,
    output reg  [7:0]  rx_peek = 0,          // byte at the read pointer, 1-cycle latency
    input  wire        rx_pop,               // 1-cycle strobe
    input  wire        rx_done,              // 1-cycle strobe: release the datagram
    output reg  [23:0] rx_bad = 0,           // truncated / errored / oversize
    // TX from the GD32
    input  wire [31:0] tx_peer_ip,
    input  wire [15:0] tx_peer_port, tx_local_port,
    input  wire        tx_push,              // 1-cycle strobe
    input  wire [7:0]  tx_push_data,
    input  wire        tx_go,                // 1-cycle strobe
    output reg         tx_busy = 0,
    output reg  [9:0]  tx_len = 0,
    // TX to udp_tx_arb2
    output wire        m_hdr_valid, input wire m_hdr_ready,
    output wire [31:0] m_source_ip, m_dest_ip,
    output wire [15:0] m_source_port, m_dest_port, m_length,
    output wire [7:0]  m_tdata, output wire m_tvalid, m_tlast, input wire m_tready
);
reg [7:0] rx_mem [0:511];
reg [7:0] tx_mem [0:511];

// ---------------------------------------------------------------- RX
reg        r_active = 0, r_ok = 0;
reg [9:0]  r_cnt = 0;
reg [8:0]  r_rd = 0;
reg [15:0] r_len = 0;
assign can_accept  = !rx_full && !r_active;
assign s_hdr_ready = can_accept;
assign s_tready    = r_active;

always @(posedge clk) rx_peek <= rx_mem[r_rd];

always @(posedge clk) begin
    if (rst) begin
        rx_full <= 0; r_active <= 0; r_rd <= 0;
    end else begin
        if (s_hdr_valid && s_hdr_ready) begin
            r_active <= 1; r_cnt <= 0; r_len <= s_length - 16'd8;
            r_ok <= (s_length > 16'd8) && (s_length <= 16'd520);
            rx_peer_ip <= s_source_ip; rx_peer_port <= s_source_port; rx_local_port <= s_dest_port;
        end
        if (s_tvalid && s_tready) begin
            if (r_cnt < 10'd512) rx_mem[r_cnt[8:0]] <= s_tdata;
            r_cnt <= r_cnt + 10'd1;
            if (s_tuser) r_ok <= 0;
            if (s_tlast) begin
                r_active <= 0;
                if (r_ok && !s_tuser && {6'd0, r_cnt} + 16'd1 == r_len) begin
                    rx_full <= 1; rx_len <= r_len; r_rd <= 0;
                end else rx_bad <= rx_bad + 24'd1;
            end
        end
        if (rx_full) begin
            if (rx_pop && {7'd0, r_rd} < rx_len) begin
                r_rd <= r_rd + 9'd1;
                if ({7'd0, r_rd} + 16'd1 == rx_len) rx_full <= 0;   // last byte popped
            end
            if (rx_done) rx_full <= 0;
        end
    end
end

// ---------------------------------------------------------------- TX
localparam T_IDLE = 2'd0, T_HDR = 2'd1, T_RD = 2'd2, T_DAT = 2'd3;
reg [1:0]  t_st = T_IDLE;
reg [9:0]  t_i = 0;
reg [7:0]  t_q = 0;
reg [31:0] t_ip = 0;
reg [15:0] t_sp = 0, t_dp = 0;
always @(posedge clk) t_q <= tx_mem[t_i[8:0]];

assign m_hdr_valid   = (t_st == T_HDR);
assign m_source_ip   = local_ip;
assign m_dest_ip     = t_ip;
assign m_source_port = t_sp;
assign m_dest_port   = t_dp;
assign m_length      = {6'd0, tx_len} + 16'd8;
assign m_tdata       = t_q;
assign m_tvalid      = (t_st == T_DAT);
assign m_tlast       = (t_i == tx_len - 10'd1);

always @(posedge clk) begin
    if (rst) begin
        t_st <= T_IDLE; tx_busy <= 0; tx_len <= 0;
    end else begin
        if (tx_push && !tx_busy && tx_len < 10'd512) begin
            tx_mem[tx_len[8:0]] <= tx_push_data; tx_len <= tx_len + 10'd1;
        end
        case (t_st)
        T_IDLE: if (tx_go && tx_len != 0 && local_ip != 0) begin
            t_ip <= tx_peer_ip; t_sp <= tx_local_port; t_dp <= tx_peer_port;
            tx_busy <= 1; t_i <= 0; t_st <= T_HDR;
        end
        T_HDR: if (m_hdr_ready) t_st <= T_RD;
        T_RD:  t_st <= T_DAT;                              // t_q valid next cycle
        T_DAT: if (m_tready) begin
            if (m_tlast) begin t_st <= T_IDLE; tx_busy <= 0; tx_len <= 0; end
            else begin t_i <= t_i + 10'd1; t_st <= T_RD; end
        end
        endcase
    end
end
endmodule
