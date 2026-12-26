// MRV308_Rebuild slow-path TCP engine, 8 connection slots (docs/01 §4.5, docs/03 §2.5).
// Verilog-2001, core_clk (62.5 MHz) domain.
//
// STATUS: written offline 2026-12-03. 2026-12-04: tb_tcp_engine PASS (1001 checks) in Icarus Verilog 13.0; synthesizes in HqFPGA 3.0.5 (-infer_rom off). Not yet on hardware.
//
// Slots:   0..5 HTTP (passive, port http_port)
//          6    iperf3 control (passive on iperf_port, or active open by the GD32)
//          7    iperf3 data    (passive on iperf_port while data_expect=1 and the SYN comes
//                               from the control peer, or active open); can be handed to
//                               the line-rate fast path (state FASTPATH) and resumed.
// Beyond capacity, a STATELESS busy responder answers: SYN-ACK with a cookie ISN, then
// one segment "503 + Retry-After" (HTTP) or the single byte 0xFF = ACCESS_DENIED (iperf3),
// with FIN. No per-connection state, no retransmission, never an RST for capacity.
//
// Structure
//   A. RX front end   : parses IP/TCP headers byte by byte, verifies the checksum, stalls
//                       the stream while the engine looks up the slot, then writes accepted
//                       payload straight into the slot's RX ring at its sequence offset.
//   E. engine         : the ONLY writer of per-slot state. Slot arrays are read through one
//                       index (cs), so they map to single-port distributed RAM. Every
//                       operation is LOAD -> modify (working regs w_*) -> STORE.
//                       Operations: lookup, segment processing, GD32 command, 1 ms timer
//                       scan, transmit selection.
//   B. TX builder     : given a descriptor, sums the payload (pass 1), then emits the
//                       IP header request, TCP header and payload (pass 2).
//
// Rings are addressed by sequence number: the byte with sequence s of slot n lives at
// tx_mem[{n, s[9:0]}] (1 KiB) / rx_mem[{n, s[8:0]}] (512 B). Retransmission is therefore
// just snd_nxt <= snd_una (go-back-N); no separate retransmission buffer exists.
//
// Simplifications (documented in docs/01 §4.5):
//   * no delayed ACK, no SACK/timestamps, no urgent data, no IP options (IHL must be 5)
//   * out-of-order segments are dropped and answered with a duplicate ACK
//   * no zero-window probing; the idle timeout bounds a stalled peer
//   * ISS and the busy-cookie come from an LFSR / simple mix, adequate on a LAN, not
//     RFC 6528-strength
module tcp_engine #(
    parameter MSS_TX        = 536,           // max payload per transmitted segment
    parameter MSS_ADV       = 536,           // advertised MSS, slots 0..6
    parameter MSS_ADV_DATA  = 1460,          // advertised MSS, slot 7 (fast path takes over)
    parameter [3:0] DATA_WS = 4'd7,          // window scale offered on slot 7
    parameter BUSY_HTTP_LEN = 239,           // bytes in BUSY_ROM_FILE (rtl/busy503.txt), <= 256
    parameter BUSY_ROM_FILE = "busy503.hex",
    parameter TIME_WAIT_MS  = 2000           // testbenches shorten it
)(
    input  wire        clk,
    input  wire        rst,
    input  wire [31:0] local_ip,
    input  wire        ms_tick,
    // configuration (docs/03 §2.5 listener/timeout registers)
    input  wire [15:0] http_port,
    input  wire [15:0] iperf_port,
    input  wire        listen_http,
    input  wire        listen_iperf,
    input  wire        data_expect,          // GD32: iperf3 CREATE_STREAMS sent, accept slot 7
    input  wire [15:0] idle_new_ms,          // connection with no data received yet
    input  wire [15:0] idle_ka_ms,           // keep-alive idle
    input  wire [15:0] rto_init_ms,
    input  wire [2:0]  rto_max_retries,
    // IP RX (from protocol demux; non-TCP traffic is drained)
    input  wire        s_hdr_valid,
    output wire        s_hdr_ready,
    input  wire [3:0]  s_ihl,
    input  wire [15:0] s_length,
    input  wire [7:0]  s_protocol,
    input  wire [31:0] s_source_ip,
    input  wire [31:0] s_dest_ip,
    input  wire [7:0]  s_tdata,
    input  wire        s_tvalid, s_tlast, s_tuser,
    output wire        s_tready,
    // IP TX (to IP TX arbiter)
    output wire        m_hdr_valid,
    input  wire        m_hdr_ready,
    output wire [15:0] m_length,
    output wire [7:0]  m_protocol,
    output wire [7:0]  m_ttl,
    output wire [31:0] m_source_ip,
    output wire [31:0] m_dest_ip,
    output wire [7:0]  m_tdata,
    output wire        m_tvalid, m_tlast,
    output wire        m_tuser,
    input  wire        m_tready,
    // GD32 data ports (from the SPI register file, FIFO region docs/03 §2.9)
    input  wire        tx_push,              // 1-cycle strobe
    input  wire [2:0]  tx_push_slot,
    input  wire [7:0]  tx_push_data,
    input  wire        tx_commit,            // 1-cycle strobe: everything pushed so far on
    input  wire [2:0]  tx_commit_slot,       //   tx_commit_slot may now be transmitted
    input  wire        rx_pop,               // 1-cycle strobe
    input  wire [2:0]  rx_pop_slot,
    input  wire [2:0]  rx_peek_slot,
    output reg  [7:0]  rx_peek_data = 0,     // head byte of rx_peek_slot, 1-cycle latency
    // GD32 commands (docs/03 §2.5 CMD)
    input  wire        cmd_valid,            // 1-cycle strobe
    input  wire [2:0]  cmd_slot,
    input  wire [2:0]  cmd_code,             // 1 CLOSE 2 ABORT 3 CONNECT 4 ACK_EVENT 5 SELECT 6 FP_HANDOFF 7 FP_RESUME
    input  wire [31:0] cmd_ip,
    input  wire [15:0] cmd_port,
    input  wire [15:0] cmd_lport,
    input  wire [31:0] fp_snd_nxt,           // for FP_RESUME
    input  wire [31:0] fp_rcv_nxt,
    output wire        cmd_busy,
    // per-slot status, packed slot 0 in the LSBs
    output wire [8*4-1:0]  slot_state,
    output wire [8*6-1:0]  slot_flags,       // b0 FIN seen, b1 reset by peer, b2 timed out/aborted,
                                             // b3 unused, b4 connected (new), b5 closed
    output wire [8*10-1:0] slot_rx_avail,
    output wire [8*11-1:0] slot_tx_free,
    // detail window of the slot named by the last SELECT command
    output reg  [2:0]  win_slot = 0,
    output reg  [3:0]  win_state = 0,
    output reg  [31:0] win_peer_ip = 0,
    output reg  [15:0] win_peer_port = 0,
    output reg  [15:0] win_local_port = 0,
    output reg  [31:0] win_snd_una = 0,
    output reg  [31:0] win_snd_nxt = 0,
    output reg  [31:0] win_rcv_nxt = 0,
    output reg  [15:0] win_peer_wnd = 0,
    output reg  [3:0]  win_peer_ws = 0,
    output reg  [15:0] win_peer_mss = 0,
    output reg  [7:0]  win_retx = 0,
    output reg         win_our_ws = 0,
    // counters (24-bit, wrap; GD32 extends)
    output reg  [23:0] cnt_rx_segs = 0,
    output reg  [23:0] cnt_rx_bad = 0,       // checksum / length / header errors
    output reg  [23:0] cnt_rx_noslot = 0,    // answered with RST
    output reg  [23:0] cnt_rx_ooo = 0,       // payload not accepted (order/window)
    output reg  [23:0] cnt_tx_segs = 0,
    output reg  [23:0] cnt_rst_tx = 0,
    output reg  [23:0] cnt_retx = 0,         // RTO events
    output reg  [23:0] cnt_busy = 0,         // busy payloads sent
    output reg  [23:0] cnt_sp_drop = 0,      // stateless reply dropped (responder busy)
    output reg  [23:0] cnt_accept = 0
);

// ============================================================================ constants
localparam [3:0] ST_CLOSED = 4'd0, ST_SYN_SENT = 4'd1, ST_SYN_RCVD = 4'd2, ST_EST = 4'd3,
                 ST_FW1 = 4'd4, ST_FW2 = 4'd5, ST_CLOSE_WAIT = 4'd6, ST_CLOSING = 4'd7,
                 ST_LAST_ACK = 4'd8, ST_TIME_WAIT = 4'd9, ST_FASTPATH = 4'd10;

localparam [7:0] F_FIN = 8'h01, F_SYN = 8'h02, F_RST = 8'h04, F_PSH = 8'h08, F_ACK = 8'h10;

// visible flags
localparam VF_FIN = 0, VF_RST = 1, VF_TIMEOUT = 2, VF_CONN = 4, VF_CLOSED = 5;
// internal flags
localparam IF_ACK = 0, IF_SYN = 1, IF_FINQ = 2, IF_FINSENT = 3, IF_RSTQ = 4, IF_GOT = 5,
           IF_OURWS = 6, IF_ACTIVE = 7;

localparam [2:0] C_CLOSE = 3'd1, C_ABORT = 3'd2, C_CONNECT = 3'd3, C_ACKEV = 3'd4,
                 C_SELECT = 3'd5, C_FP_HANDOFF = 3'd6, C_FP_RESUME = 3'd7;

localparam [15:0] TW_MS = TIME_WAIT_MS;
localparam [2:0]  CTRL_SLOT = 3'd6, DATA_SLOT = 3'd7;
localparam [10:0] MSS_TX11 = MSS_TX;          // sized copies: no part-selects of
localparam [10:0] BUSY_LEN11 = BUSY_HTTP_LEN; // untyped parameters

// ============================================================================ helpers
function seq_lt;                         // a < b in sequence space
    input [31:0] a, b;
    reg [31:0] d;
    begin d = a - b; seq_lt = d[31]; end
endfunction

function [15:0] fold;
    input [31:0] s;
    reg [31:0] t;
    begin
        t = {16'd0, s[15:0]} + {16'd0, s[31:16]};
        t = {16'd0, t[15:0]} + {16'd0, t[31:16]};
        fold = t[15:0];
    end
endfunction

function send_capable;
    input [3:0] st;
    begin
        send_capable = (st == ST_EST) || (st == ST_CLOSE_WAIT) || (st == ST_FW1) ||
                       (st == ST_CLOSING) || (st == ST_LAST_ACK);
    end
endfunction

function [10:0] sat_window;              // min(wnd << ws, 1024)
    input [15:0] wnd;
    input [3:0]  ws;
    reg [31:0] w;
    begin
        w = {16'd0, wnd} << ws;
        sat_window = (w > 32'd1024) ? 11'd1024 : w[10:0];
    end
endfunction

function [31:0] busy_cookie;             // stateless ISN for the busy responder
    input [31:0] ip;
    input [15:0] sp, dp;
    input [31:0] k;
    reg [31:0] x;
    begin
        x = ip ^ k ^ {sp, dp};
        x = {x[18:0], x[31:19]} ^ (x + 32'h9E3779B9);
        x = {x[6:0], x[31:7]} ^ (x + k);
        busy_cookie = x;
    end
endfunction

// ============================================================================ memories
reg [7:0] tx_mem [0:8191];               // 8 slots x 1 KiB  (8 EBR)
reg [7:0] rx_mem [0:4095];               // 8 slots x 512 B  (4 EBR)
reg [7:0] busy_rom [0:255];              // 1 EBR
initial $readmemh(BUSY_ROM_FILE, busy_rom);

// ============================================================================ slot state
// single-index arrays (engine only, index cs)
reg [3:0]  a_st    [0:7];
reg [31:0] a_pip   [0:7];
reg [15:0] a_pport [0:7];
reg [15:0] a_lport [0:7];
reg [31:0] a_una   [0:7];
reg [31:0] a_nxt   [0:7];
reg [31:0] a_max   [0:7];
reg [31:0] a_rcv   [0:7];
reg [15:0] a_pwnd  [0:7];
reg [3:0]  a_pws   [0:7];
reg [10:0] a_ewnd  [0:7];
reg [15:0] a_pmss  [0:7];
reg [15:0] a_rto   [0:7];
reg [2:0]  a_retry [0:7];
reg [15:0] a_idle  [0:7];
reg [7:0]  a_ifl   [0:7];
reg [7:0]  a_retx  [0:7];
// flip-flop shadows (any index; read by bus side and status outputs)
reg [3:0]  sh_st   [0:7];
reg [5:0]  sh_vfl  [0:7];
reg        sh_finq [0:7];
reg        sh_finr [0:7];                // peer FIN consumed one sequence number (internal;
                                         // unlike the visible VF_FIN bit it is not cleared
                                         // by ACK_EVENT, so rx_avail stays exact)
reg [15:0] sh_una16[0:7];
reg [15:0] sh_rcv16[0:7];
reg [15:0] wr16    [0:7];                // next TX ring write sequence (low 16 bits)
reg [127:0] wc16_v;                     // wc16 of slot n = wc16_v[16n +: 16]: committed end: bytes before it may be sent.
                                         // Without it the engine would transmit every byte
                                         // as the GD32 trickles it in over SPI.
reg [15:0] rd16    [0:7];                // next RX ring read sequence (low 16 bits)

integer ii;
initial begin
    for (ii = 0; ii < 8; ii = ii + 1) begin
        a_st[ii] = 0; a_pip[ii] = 0; a_pport[ii] = 0; a_lport[ii] = 0; a_una[ii] = 0;
        a_nxt[ii] = 0; a_max[ii] = 0; a_rcv[ii] = 0; a_pwnd[ii] = 0; a_pws[ii] = 0;
        a_ewnd[ii] = 0; a_pmss[ii] = 0; a_rto[ii] = 0; a_retry[ii] = 0; a_idle[ii] = 0;
        a_ifl[ii] = 0; a_retx[ii] = 0;
        sh_st[ii] = 0; sh_vfl[ii] = 0; sh_finq[ii] = 0; sh_finr[ii] = 0; sh_una16[ii] = 0; sh_rcv16[ii] = 0;
        wr16[ii] = 0; wc16_v[ii*16 +: 16] = 0; rd16[ii] = 0;
    end
end

// ---------------------------------------------------------------- per-slot status
wire [15:0] rx_used  [0:7];
wire [15:0] tx_used  [0:7];
wire        slot_free[0:7];
genvar g;
generate for (g = 0; g < 8; g = g + 1) begin : status
    assign rx_used[g] = sh_rcv16[g] - rd16[g] - {15'd0, sh_finr[g]};
    assign tx_used[g] = wr16[g] - sh_una16[g];
    assign slot_free[g] = (sh_st[g] == ST_CLOSED) && (sh_vfl[g] == 6'd0);
    assign slot_state[g*4 +: 4]     = sh_st[g];
    assign slot_flags[g*6 +: 6]     = sh_vfl[g];
    assign slot_rx_avail[g*10 +: 10] = (rx_used[g] > 16'd512) ? 10'd0 : rx_used[g][9:0];
    // TX space only while the GD32 may still write: established/close-wait and no FIN queued
    assign slot_tx_free[g*11 +: 11] =
        ((sh_st[g] == ST_EST || sh_st[g] == ST_CLOSE_WAIT) && !sh_finq[g] && tx_used[g] <= 16'd1024)
        ? (11'd1024 - tx_used[g][10:0]) : 11'd0;
end endgenerate

// GD32 ring access, guarded so a misbehaving master cannot corrupt unacknowledged data
wire push_ok = tx_push && (sh_st[tx_push_slot] == ST_EST || sh_st[tx_push_slot] == ST_CLOSE_WAIT) &&
               !sh_finq[tx_push_slot] && (tx_used[tx_push_slot] < 16'd1024);
wire pop_ok  = rx_pop && (rx_used[rx_pop_slot] != 16'd0) && (rx_used[rx_pop_slot] <= 16'd512);

always @(posedge clk) begin
    if (push_ok) tx_mem[{tx_push_slot, wr16[tx_push_slot][9:0]}] <= tx_push_data;
    rx_peek_data <= rx_mem[{rx_peek_slot, rd16[rx_peek_slot][8:0]}];
end

// ============================================================================ A. RX front end
localparam [2:0] A_IDLE = 3'd0, A_HDR = 3'd1, A_WAITLK = 3'd2, A_PAY = 3'd3, A_DRAIN = 3'd4,
                 A_WAITPROC = 3'd5;
reg [2:0]  a_state = A_IDLE;
reg [15:0] a_idx = 0;                    // TCP byte index
reg [15:0] r_tcplen = 0;
reg [5:0]  r_hlen = 6'd20;
reg [31:0] r_src = 0;
reg [15:0] r_sport = 0, r_dport = 0, r_wnd = 0, r_mss = 0;
reg [31:0] r_seq = 0, r_ack = 0;
reg [7:0]  r_flags = 0;
reg [3:0]  r_ws = 0;
reg        r_ws_present = 0;
reg [15:0] r_plen = 0;
reg        r_err = 0;                    // truncated, malformed or tuser
reg        r_last_seen = 0;
reg [31:0] r_sum = 0;
reg [7:0]  r_hi = 0;
reg        r_csum_ok = 0;
// option parser
reg [1:0]  o_state = 0;                  // 0 kind, 1 len, 2 data
reg [7:0]  o_kind = 0, o_len = 0, o_pos = 0;
reg        o_end = 0;
// toggles to/from the engine
reg        lk_req_t = 0, proc_req_t = 0;
reg        lk_ack_t = 0, proc_ack_t = 0;  // driven by the engine
reg        lk_found = 0, lk_accept = 0;  // engine results
reg [2:0]  lk_slot = 0;

wire r_syn  = r_flags[1];
wire r_rstf = r_flags[2];
wire r_ackf = r_flags[4];
wire r_finf = r_flags[0];

assign s_hdr_ready = (a_state == A_IDLE);
assign s_tready    = (a_state == A_HDR) || (a_state == A_PAY) || (a_state == A_DRAIN);

wire        a_byte   = s_tvalid && s_tready;
wire [15:0] a_word   = {r_hi, s_tdata};
// running sum including the byte now on the bus (used on the last byte)
wire [31:0] a_sum_now = a_idx[0] ? r_sum + {16'd0, a_word} : r_sum + {16'd0, s_tdata, 8'h00};
wire [15:0] a_hlen_now = {10'd0, s_tdata[7:4], 2'b00};

always @(posedge clk) begin
    if (rst) begin
        a_state <= A_IDLE; lk_req_t <= 0; proc_req_t <= 0;
    end else begin
        case (a_state)
        A_IDLE: if (s_hdr_valid) begin
            a_idx <= 0; r_err <= 0; r_last_seen <= 0; r_src <= s_source_ip;
            r_mss <= 0; r_ws <= 0; r_ws_present <= 0; r_hlen <= 6'd20;
            o_state <= 0; o_end <= 0;
            r_tcplen <= s_length - 16'd20;
            // pseudo header: src, dst, protocol, TCP length
            r_sum <= {16'd0, s_source_ip[31:16]} + {16'd0, s_source_ip[15:0]} +
                     {16'd0, s_dest_ip[31:16]} + {16'd0, s_dest_ip[15:0]} +
                     32'd6 + {16'd0, s_length - 16'd20};
            if (s_protocol == 8'd6 && s_ihl == 4'd5 && local_ip != 0 && s_dest_ip == local_ip &&
                s_length >= 16'd40)
                a_state <= A_HDR;
            else if (s_length > 16'd20)
                a_state <= A_DRAIN;
            // else: no payload beat expected. VERIFY that ip_eth_rx emits no beat for an
            // IP packet without payload; if it does, this must drain instead.
        end
        A_DRAIN: if (a_byte && s_tlast) a_state <= A_IDLE;
        A_HDR: if (a_byte) begin
            a_idx <= a_idx + 16'd1;
            if (!a_idx[0]) r_hi <= s_tdata; else r_sum <= r_sum + {16'd0, a_word};
            if (s_tuser) r_err <= 1;
            case (a_idx)
                16'd0: r_sport[15:8] <= s_tdata;  16'd1: r_sport[7:0] <= s_tdata;
                16'd2: r_dport[15:8] <= s_tdata;  16'd3: r_dport[7:0] <= s_tdata;
                16'd4: r_seq[31:24] <= s_tdata;   16'd5: r_seq[23:16] <= s_tdata;
                16'd6: r_seq[15:8]  <= s_tdata;   16'd7: r_seq[7:0]   <= s_tdata;
                16'd8: r_ack[31:24] <= s_tdata;   16'd9: r_ack[23:16] <= s_tdata;
                16'd10: r_ack[15:8] <= s_tdata;   16'd11: r_ack[7:0]  <= s_tdata;
                16'd12: begin
                    r_hlen <= a_hlen_now[5:0];
                    if (a_hlen_now < 16'd20 || a_hlen_now > r_tcplen) r_err <= 1;
                end
                16'd13: r_flags <= s_tdata;
                16'd14: r_wnd[15:8] <= s_tdata;   16'd15: r_wnd[7:0] <= s_tdata;
                default: ;
            endcase
            // options (bytes 20 .. hlen-1)
            if (a_idx >= 16'd20 && !o_end) begin
                case (o_state)
                2'd0: begin
                    o_kind <= s_tdata;
                    if (s_tdata == 8'd0) o_end <= 1;          // EOL
                    else if (s_tdata != 8'd1) o_state <= 2'd1; // not NOP
                end
                2'd1: begin
                    o_len <= s_tdata; o_pos <= 8'd2;
                    if (s_tdata < 8'd2) o_end <= 1;            // malformed: stop parsing
                    else o_state <= (s_tdata == 8'd2) ? 2'd0 : 2'd2;
                end
                default: begin
                    if (o_kind == 8'd2 && o_len == 8'd4) begin
                        if (o_pos == 8'd2) r_mss[15:8] <= s_tdata;
                        if (o_pos == 8'd3) r_mss[7:0]  <= s_tdata;
                    end
                    if (o_kind == 8'd3 && o_len == 8'd3 && o_pos == 8'd2) begin
                        r_ws <= (s_tdata > 8'd14) ? 4'd14 : s_tdata[3:0];
                        r_ws_present <= 1;
                    end
                    o_pos <= o_pos + 8'd1;
                    if (o_pos + 8'd1 == o_len) o_state <= 2'd0;
                end
                endcase
            end
            if (s_tlast) r_last_seen <= 1;
            // end of header (hlen known since byte 12; index 12 itself uses a_hlen_now)
            if ((a_idx >= 16'd19) && (a_idx + 16'd1 == {10'd0, r_hlen})) begin
                r_plen <= r_tcplen - {10'd0, r_hlen};
                if (s_tlast && r_tcplen != {10'd0, r_hlen}) r_err <= 1;     // truncated
                if (!s_tlast && r_tcplen == {10'd0, r_hlen}) r_err <= 1;    // longer than IP said
                if (r_tcplen == {10'd0, r_hlen}) r_sum <= a_sum_now;        // segment ends here
                lk_req_t <= ~lk_req_t;
                a_state <= A_WAITLK;
            end else if (s_tlast) begin
                r_err <= 1; r_plen <= 0; r_sum <= a_sum_now;                // ended inside header
                proc_req_t <= ~proc_req_t;
                a_state <= A_WAITPROC;
            end
        end
        A_WAITLK: if (lk_ack_t == lk_req_t) begin
            if (r_plen == 0 || r_last_seen) begin
                r_csum_ok <= (fold(r_sum) == 16'hFFFF);
                proc_req_t <= ~proc_req_t;
                a_state <= A_WAITPROC;
            end else begin
                a_idx <= 0;                                         // now counts payload bytes
                a_state <= A_PAY;
            end
        end
        A_PAY: if (a_byte) begin
            a_idx <= a_idx + 16'd1;
            // payload starts at TCP offset hlen (even), so payload parity = TCP parity
            if (!a_idx[0]) r_hi <= s_tdata; else r_sum <= r_sum + {16'd0, a_word};
            if (s_tuser) r_err <= 1;
            if (lk_accept && a_idx < r_plen)
                rx_mem[{lk_slot, r_seq[8:0] + a_idx[8:0]}] <= s_tdata;
            if (s_tlast) begin
                if (a_idx + 16'd1 != r_plen) r_err <= 1;
                r_csum_ok <= (fold(a_sum_now) == 16'hFFFF);
                proc_req_t <= ~proc_req_t;
                a_state <= A_WAITPROC;
            end
        end
        A_WAITPROC: if (proc_ack_t == proc_req_t) a_state <= A_IDLE;
        default: a_state <= A_IDLE;
        endcase
    end
end

// ============================================================================ B. TX builder
// descriptor (written by the engine while idle, read here while busy)
reg        d_req_t = 0, d_ack_t = 0;
reg [2:0]  d_slot = 0;
reg [1:0]  d_src = 0;                    // 0 TX ring, 1 busy ROM (HTTP 503), 2 single 0xFF byte
reg [31:0] d_ip = 0, d_seq = 0, d_ack = 0;
reg [15:0] d_sport = 0, d_dport = 0, d_wnd = 0, d_mss = 0;
reg [7:0]  d_flags = 0;
reg [1:0]  d_opt = 0;                    // 0 none, 1 MSS, 2 MSS + NOP + WS
reg [3:0]  d_ws = 0;
reg [10:0] d_len = 0;
wire       tx_busy = (d_req_t != d_ack_t);

localparam [2:0] B_IDLE = 3'd0, B_SUM = 3'd1, B_HDR = 3'd2, B_TH = 3'd3, B_RD = 3'd4,
                 B_WAIT = 3'd5, B_DAT = 3'd6;
reg [2:0]  b_state = B_IDLE;
reg [10:0] b_i = 0;                      // read index
reg [10:0] b_d = 0;                      // data index while emitting
reg [5:0]  b_h = 0;                      // header byte index
reg [31:0] b_sum = 0;
reg [7:0]  b_hi = 0;
reg [15:0] b_csum = 0;
reg [7:0]  txm_q = 0, rom_q = 0;
wire [5:0] b_hlen = (d_opt == 2'd0) ? 6'd20 : (d_opt == 2'd1) ? 6'd24 : 6'd28;
wire [7:0] b_q = (d_src == 2'd0) ? txm_q : (d_src == 2'd1) ? rom_q : 8'hFF;
wire [9:0] b_ring_addr = d_seq[9:0] + b_i[9:0];

always @(posedge clk) begin
    txm_q <= tx_mem[{d_slot, b_ring_addr}];
    rom_q <= busy_rom[b_i[7:0]];
end

// header words except the checksum, plus the pseudo header (TCP length = hlen + len)
wire [31:0] b_hsum =
      {16'd0, local_ip[31:16]} + {16'd0, local_ip[15:0]} + {16'd0, d_ip[31:16]} + {16'd0, d_ip[15:0]}
    + 32'd6 + {26'd0, b_hlen} + {21'd0, d_len}
    + {16'd0, d_sport} + {16'd0, d_dport}
    + {16'd0, d_seq[31:16]} + {16'd0, d_seq[15:0]} + {16'd0, d_ack[31:16]} + {16'd0, d_ack[15:0]}
    + {16'd0, b_hlen[5:2], 4'd0, d_flags} + {16'd0, d_wnd}
    + ((d_opt != 2'd0) ? (32'h0204 + {16'd0, d_mss}) : 32'd0)
    + ((d_opt == 2'd2) ? (32'h0103 + {16'd0, 8'h03, 4'd0, d_ws}) : 32'd0);

reg [7:0] b_hbyte;
always @* begin
    case (b_h)
        6'd0:  b_hbyte = d_sport[15:8];  6'd1:  b_hbyte = d_sport[7:0];
        6'd2:  b_hbyte = d_dport[15:8];  6'd3:  b_hbyte = d_dport[7:0];
        6'd4:  b_hbyte = d_seq[31:24];   6'd5:  b_hbyte = d_seq[23:16];
        6'd6:  b_hbyte = d_seq[15:8];    6'd7:  b_hbyte = d_seq[7:0];
        6'd8:  b_hbyte = d_ack[31:24];   6'd9:  b_hbyte = d_ack[23:16];
        6'd10: b_hbyte = d_ack[15:8];    6'd11: b_hbyte = d_ack[7:0];
        6'd12: b_hbyte = {b_hlen[5:2], 4'd0};
        6'd13: b_hbyte = d_flags;
        6'd14: b_hbyte = d_wnd[15:8];    6'd15: b_hbyte = d_wnd[7:0];
        6'd16: b_hbyte = b_csum[15:8];   6'd17: b_hbyte = b_csum[7:0];
        6'd20: b_hbyte = 8'd2;           6'd21: b_hbyte = 8'd4;
        6'd22: b_hbyte = d_mss[15:8];    6'd23: b_hbyte = d_mss[7:0];
        6'd24: b_hbyte = 8'd1;           6'd25: b_hbyte = 8'd3;
        6'd26: b_hbyte = 8'd3;           6'd27: b_hbyte = {4'd0, d_ws};
        default: b_hbyte = 8'd0;         // 18, 19: urgent pointer
    endcase
end

assign m_hdr_valid = (b_state == B_HDR);
assign m_length    = 16'd20 + {10'd0, b_hlen} + {5'd0, d_len};
assign m_protocol  = 8'd6;
assign m_ttl       = 8'd64;
assign m_source_ip = local_ip;
assign m_dest_ip   = d_ip;
assign m_tuser     = 1'b0;
assign m_tvalid    = (b_state == B_TH) || (b_state == B_DAT);
assign m_tdata     = (b_state == B_TH) ? b_hbyte : b_q;
assign m_tlast     = ((b_state == B_TH) && (b_h == b_hlen - 6'd1) && (d_len == 0)) ||
                     ((b_state == B_DAT) && (b_d == d_len - 11'd1));

always @(posedge clk) begin
    if (rst) begin
        b_state <= B_IDLE; d_ack_t <= 0;
    end else begin
        case (b_state)
        B_IDLE: if (tx_busy) begin
            b_i <= 0; b_sum <= 0;
            b_state <= B_SUM;
        end
        // pass 1: sum the payload. Address b_i is presented; its byte arrives next cycle.
        B_SUM: begin
            if (b_i != 0) begin
                if (!b_i[0]) b_sum <= b_sum + {16'd0, b_hi, b_q};     // byte b_i-1 is odd
                else         b_hi  <= b_q;                            // byte b_i-1 is even
            end
            if (b_i == d_len) begin
                b_state <= B_HDR;
            end
            b_i <= b_i + 11'd1;
        end
        B_HDR: begin
            // fold in a trailing odd byte, then the header
            b_csum <= ~fold(b_hsum + b_sum + (d_len[0] ? {16'd0, b_hi, 8'h00} : 32'd0));
            if (m_hdr_ready) begin b_h <= 0; b_state <= B_TH; end
        end
        B_TH: if (m_tready) begin
            if (b_h == b_hlen - 6'd1) begin
                if (d_len == 0) begin b_state <= B_IDLE; d_ack_t <= d_req_t; cnt_tx_segs <= cnt_tx_segs + 24'd1; end
                else begin b_d <= 0; b_i <= 0; b_state <= B_RD; end
            end else b_h <= b_h + 6'd1;
        end
        B_RD:   b_state <= B_WAIT;                                   // b_i presented to the RAM
        B_WAIT: b_state <= B_DAT;                                    // b_q valid
        B_DAT: if (m_tready) begin
            if (b_d == d_len - 11'd1) begin
                b_state <= B_IDLE; d_ack_t <= d_req_t; cnt_tx_segs <= cnt_tx_segs + 24'd1;
            end else begin
                b_d <= b_d + 11'd1; b_i <= b_i + 11'd1; b_state <= B_RD;
            end
        end
        default: b_state <= B_IDLE;
        endcase
    end
end
// Note: b_csum is registered in B_HDR every cycle while waiting for m_hdr_ready; b_sum and
// b_hi are final once B_SUM has passed index d_len, so the value is stable before byte 16.

// ============================================================================ E. engine
localparam [3:0] E_IDLE = 4'd0, E_LK = 4'd1, E_PROC0 = 4'd2, E_LOAD = 4'd3, E_P1 = 4'd4,
                 E_PNEW = 4'd5, E_STORE = 4'd6, E_C1 = 4'd7, E_S1 = 4'd8, E_TSEL = 4'd9,
                 E_TB1 = 4'd10, E_TB2 = 4'd11, E_CLR = 4'd12;
localparam [1:0] OP_PROC = 2'd0, OP_CMD = 2'd1, OP_SCAN = 2'd2, OP_TX = 2'd3;

reg [3:0]  e_state = E_IDLE;
reg [1:0]  op = 0;
reg [2:0]  cs = 0;
reg [2:0]  rr = 0;                       // round-robin start for TX selection
reg [3:0]  cnt8 = 0;
reg        scan_pending = 0;

// lookup results beyond lk_found/lk_slot/lk_accept
reg [31:0] lk_ctrl_ip = 0;

// command latch
reg        cmd_pend = 0;
reg [2:0]  c_slot = 0, c_code = 0;
reg [31:0] c_ip = 0;
reg [15:0] c_port = 0, c_lport = 0;
assign cmd_busy = cmd_pend;

// stateless reply queue (one entry)
reg        sp_pend = 0;
reg [31:0] sp_ip = 0, sp_seq = 0, sp_ack = 0;
reg [15:0] sp_sport = 0, sp_dport = 0;
reg [7:0]  sp_flags = 0;
reg        sp_opt = 0;
reg [1:0]  sp_src = 0;
reg [10:0] sp_len = 0;

// working copy of the current slot
reg [3:0]  w_st;   reg [31:0] w_pip;  reg [15:0] w_pport, w_lport;
reg [31:0] w_una, w_nxt, w_max, w_rcv;
reg [15:0] w_pwnd; reg [3:0] w_pws;  reg [10:0] w_ewnd; reg [15:0] w_pmss;
reg [15:0] w_rto;  reg [2:0] w_retry; reg [15:0] w_idle;
reg [7:0]  w_ifl;  reg [5:0] w_vfl;  reg [7:0] w_retx;
reg        w_finr;
reg        w_init;                       // STORE also (re)initialises the ring pointers
reg [15:0] w_wr16, w_rd16;
reg [10:0] tb_len;

reg [31:0] lfsr = 32'h1F2E3D4C;
reg [31:0] secret = 32'h0;

// ---- combinational: does slot cs need transmission? (TX selection)
// committed end of TX data in sequence space. The difference is SIGN-extended: after our
// FIN is acknowledged snd_una is one past it (difference -1); range is -1 .. 1024.
wire [15:0] cs_wdiff    = wc16_v[cs*16 +: 16] - sh_una16[cs];
wire [31:0] cs_wdiff32  = {{16{cs_wdiff[15]}}, cs_wdiff};
wire [31:0] cs_wrq      = a_una[cs] + cs_wdiff32;
wire [31:0] cs_inflight = a_nxt[cs] - a_una[cs];
wire        cs_data     = send_capable(a_st[cs]) && seq_lt(a_nxt[cs], cs_wrq) &&
                          (cs_inflight < {21'd0, a_ewnd[cs]});
wire        cs_fin      = send_capable(a_st[cs]) && a_ifl[cs][IF_FINQ] && (a_nxt[cs] == cs_wrq);
wire        cs_need     = (a_st[cs] != ST_CLOSED) && (a_st[cs] != ST_FASTPATH) &&
                          (a_ifl[cs][IF_RSTQ] || a_ifl[cs][IF_SYN] || a_ifl[cs][IF_ACK] || cs_data || cs_fin);
wire        cs_match    = (a_st[cs] != ST_CLOSED) && (a_pip[cs] == r_src) &&
                          (a_pport[cs] == r_sport) && (a_lport[cs] == r_dport);
wire        cs_accepts  = ((a_st[cs] == ST_SYN_RCVD) && r_ackf) || (a_st[cs] == ST_EST) ||
                          (a_st[cs] == ST_FW1) || (a_st[cs] == ST_FW2);
wire [15:0] cs_rxfree   = 16'd512 - (sh_rcv16[cs] - rd16[cs]);

// free HTTP slot (priority 0..5) from the FF shadows
reg       free_http_any;
reg [2:0] free_http_idx;
integer   fj;                            // own loop variable: never shared with clocked blocks
always @* begin
    free_http_any = 1'b0; free_http_idx = 3'd0;
    for (fj = 5; fj >= 0; fj = fj - 1)
        if (slot_free[fj]) begin free_http_any = 1'b1; free_http_idx = fj; end
end

// temporaries for E_P1 / E_PNEW / E_C1 / E_S1 / E_TB2 (blocking, local to one cycle)
reg [3:0]  t_st;   reg [31:0] t_una, t_nxt, t_max, t_rcv, t_wrq;
reg [15:0] t_pwnd, t_idle, t_rto; reg [3:0] t_pws; reg [10:0] t_ewnd; reg [15:0] t_pmss;
reg [2:0]  t_retry; reg [7:0] t_ifl; reg [5:0] t_vfl; reg [7:0] t_retx;
reg        t_finacked, t_ok, t_alloc, t_init, t_finr;
reg [2:0]  t_aslot;
reg        t_aws;
reg [15:0] t_rd16, t_wr16;
reg        t_sp;   reg [31:0] t_sp_seq, t_sp_ack; reg [7:0] t_sp_flags;
reg        t_sp_opt; reg [1:0] t_sp_src; reg [10:0] t_sp_len;
reg [31:0] t_cookie, t_ofs, t_iss;
reg [10:0] t_avail, t_room, t_len, t_lim;
reg        t_fin;
reg [15:0] t_free;

always @(posedge clk) begin
    lfsr <= {lfsr[30:0], lfsr[31] ^ lfsr[21] ^ lfsr[1] ^ lfsr[0]};

    // ---- ring pointer updates by the GD32 (any time; STORE with w_init overrides below)
    if (push_ok) wr16[tx_push_slot] <= wr16[tx_push_slot] + 16'd1;
    if (pop_ok)  rd16[rx_pop_slot]  <= rd16[rx_pop_slot] + 16'd1;
    if (tx_commit)                       // includes a push to the same slot in this cycle
        wc16_v[tx_commit_slot*16 +: 16] <= wr16[tx_commit_slot] +
                                ((push_ok && tx_push_slot == tx_commit_slot) ? 16'd1 : 16'd0);

    // ---- command latch (one deep; cmd_busy tells the GD32 to wait)
    if (cmd_valid && !cmd_pend) begin
        cmd_pend <= 1; c_slot <= cmd_slot; c_code <= cmd_code;
        c_ip <= cmd_ip; c_port <= cmd_port; c_lport <= cmd_lport;
    end
    if (ms_tick) scan_pending <= 1;

    if (rst) begin
        // slot arrays are cleared one entry per cycle in E_CLR after reset, so they stay
        // single-port (distributed RAM); the FF shadows are cleared here at once
        e_state <= E_CLR; cs <= 0;
        lk_ack_t <= lk_req_t; proc_ack_t <= proc_req_t; d_req_t <= d_ack_t;
        sp_pend <= 0; cmd_pend <= 0; scan_pending <= 0; secret <= lfsr;
        for (ii = 0; ii < 8; ii = ii + 1) begin
            sh_st[ii] <= ST_CLOSED; sh_vfl[ii] <= 0; sh_finq[ii] <= 0; sh_finr[ii] <= 0;
        end
    end else begin
        case (e_state)
        E_CLR: begin
            a_st[cs] <= ST_CLOSED; a_ifl[cs] <= 0; a_rto[cs] <= 0; a_idle[cs] <= 0;
            if (cs == 3'd7) e_state <= E_IDLE;
            cs <= cs + 3'd1;
        end
        // ------------------------------------------------------------------ dispatch
        E_IDLE: begin
            if (lk_req_t != lk_ack_t) begin
                cs <= 0; cnt8 <= 0; lk_found <= 0; lk_accept <= 0; e_state <= E_LK;
            end else if (proc_req_t != proc_ack_t) begin
                e_state <= E_PROC0;
            end else if (cmd_pend) begin
                cs <= c_slot; op <= OP_CMD; e_state <= E_LOAD;
            end else if (scan_pending) begin
                cs <= 0; op <= OP_SCAN; e_state <= E_LOAD;
            end else if (!tx_busy && sp_pend) begin
                // stateless reply has priority over slot traffic
                d_slot <= 0; d_src <= sp_src; d_ip <= sp_ip; d_seq <= sp_seq; d_ack <= sp_ack;
                d_sport <= sp_sport; d_dport <= sp_dport; d_flags <= sp_flags;
                d_wnd <= 16'd512; d_opt <= sp_opt ? 2'd1 : 2'd0; d_mss <= MSS_ADV; d_ws <= 0;
                d_len <= sp_len; d_req_t <= ~d_req_t; sp_pend <= 0;
                if (sp_flags[2]) cnt_rst_tx <= cnt_rst_tx + 24'd1;
                if (sp_src != 2'd0) cnt_busy <= cnt_busy + 24'd1;
            end else if (!tx_busy) begin
                cs <= rr; cnt8 <= 0; e_state <= E_TSEL;
            end
        end
        // ------------------------------------------------------------------ lookup (8 cycles)
        E_LK: begin
            if (cs == CTRL_SLOT) lk_ctrl_ip <= a_pip[cs];
            if (cs_match && !lk_found) begin
                lk_found <= 1; lk_slot <= cs;
                lk_accept <= cs_accepts && (r_seq == a_rcv[cs]) && (r_plen != 0) &&
                             (r_plen <= cs_rxfree) && !r_rstf && !r_syn && !r_err;
            end
            if (cs == 3'd7) begin lk_ack_t <= lk_req_t; e_state <= E_IDLE; end
            cs <= cs + 3'd1;
        end
        // ------------------------------------------------------------------ segment processing
        E_PROC0: begin
            cnt_rx_segs <= cnt_rx_segs + 24'd1;
            if (r_err || !r_csum_ok) begin
                cnt_rx_bad <= cnt_rx_bad + 24'd1;
                proc_ack_t <= proc_req_t; e_state <= E_IDLE;
            end else if (lk_found) begin
                if (r_plen != 0 && !lk_accept) cnt_rx_ooo <= cnt_rx_ooo + 24'd1;
                cs <= lk_slot; op <= OP_PROC; e_state <= E_LOAD;
            end else begin
                e_state <= E_PNEW;
            end
        end
        E_LOAD: begin
            w_st <= a_st[cs]; w_pip <= a_pip[cs]; w_pport <= a_pport[cs]; w_lport <= a_lport[cs];
            w_una <= a_una[cs]; w_nxt <= a_nxt[cs]; w_max <= a_max[cs]; w_rcv <= a_rcv[cs];
            w_pwnd <= a_pwnd[cs]; w_pws <= a_pws[cs]; w_ewnd <= a_ewnd[cs]; w_pmss <= a_pmss[cs];
            w_rto <= a_rto[cs]; w_retry <= a_retry[cs]; w_idle <= a_idle[cs];
            w_ifl <= a_ifl[cs]; w_vfl <= sh_vfl[cs]; w_retx <= a_retx[cs]; w_init <= 0;
            w_finr <= sh_finr[cs];
            case (op)
                OP_PROC: e_state <= E_P1;
                OP_CMD:  e_state <= E_C1;
                OP_SCAN: e_state <= E_S1;
                default: e_state <= E_TB1;
            endcase
        end
        // ---- known connection
        E_P1: begin
            t_st = w_st; t_una = w_una; t_nxt = w_nxt; t_max = w_max; t_rcv = w_rcv;
            t_pwnd = w_pwnd; t_pws = w_pws; t_ewnd = w_ewnd; t_pmss = w_pmss;
            t_rto = w_rto; t_retry = w_retry; t_idle = w_idle; t_ifl = w_ifl; t_vfl = w_vfl;
            t_init = 0; t_rd16 = 0; t_sp = 0; t_finr = w_finr;
            t_wrq = w_una + cs_wdiff32;
            t_finacked = 0;
            // the slot may have changed between lookup and now: re-check the 4-tuple
            if (w_st == ST_CLOSED || w_pip != r_src || w_pport != r_sport || w_lport != r_dport) begin
                // stale lookup: ignore the segment
            end else if (r_rstf) begin
                if ((w_st == ST_SYN_SENT) ? (r_ackf && r_ack == w_nxt) : (r_seq == w_rcv)) begin
                    t_st = ST_CLOSED; t_ifl = 0; t_rto = 0;
                    t_vfl = w_vfl | (6'd1 << VF_RST) | ((w_st == ST_SYN_RCVD && !w_ifl[IF_ACTIVE]) ? 6'd0 : (6'd1 << VF_CLOSED));
                    if (w_st == ST_SYN_RCVD && !w_ifl[IF_ACTIVE]) t_vfl = 0;   // never reported: free silently
                end
            end else if (w_st == ST_FASTPATH) begin
                // fast path owns this connection; stray segments are ignored
            end else if (w_st == ST_SYN_SENT) begin
                if (r_ackf && r_ack != w_nxt) begin
                    t_sp = 1; t_sp_seq = r_ack; t_sp_ack = 0; t_sp_flags = F_RST;
                end else if (r_syn && r_ackf) begin
                    t_rcv = r_seq + 32'd1; t_init = 1; t_rd16 = t_rcv[15:0];
                    t_una = r_ack; t_pwnd = r_wnd;
                    if (!r_ws_present) begin t_ifl[IF_OURWS] = 0; t_pws = 0; end
                    else if (w_ifl[IF_OURWS]) t_pws = r_ws; else t_pws = 0;
                    t_ewnd = sat_window(r_wnd, t_pws);
                    t_pmss = (r_mss != 0) ? r_mss : 16'd536;
                    t_st = ST_EST; t_vfl = w_vfl | (6'd1 << VF_CONN);
                    t_ifl[IF_ACK] = 1; t_ifl[IF_SYN] = 0; t_rto = 0; t_retry = 0; t_idle = idle_ka_ms;
                end
            end else if (r_syn) begin
                if (w_st == ST_SYN_RCVD && r_seq + 32'd1 == w_rcv) t_ifl[IF_SYN] = 1;   // SYN retransmitted
                else t_ifl[IF_ACK] = 1;                                                  // challenge ACK
            end else if (r_ackf) begin
                t_ok = 1;
                if (w_st == ST_SYN_RCVD) begin
                    if (r_ack == w_una + 32'd1 && w_nxt == w_una + 32'd1) begin
                        t_st = ST_EST; t_vfl = w_vfl | (6'd1 << VF_CONN);
                        t_una = r_ack; t_rto = 0; t_retry = 0;
                    end else begin
                        t_ok = 0; t_sp = 1; t_sp_seq = r_ack; t_sp_ack = 0; t_sp_flags = F_RST;
                    end
                end else if (seq_lt(w_una, r_ack) && !seq_lt(w_max, r_ack)) begin
                    t_una = r_ack; t_retry = 0;
                    t_rto = (r_ack == w_max) ? 16'd0 : rto_init_ms;
                    if (seq_lt(t_nxt, r_ack)) t_nxt = r_ack;
                end else if (seq_lt(w_max, r_ack)) begin
                    t_ifl[IF_ACK] = 1;                                   // acks unsent data: re-ACK, ignore
                end
                if (t_ok) begin
                    t_pwnd = r_wnd; t_ewnd = sat_window(r_wnd, t_pws);
                    t_finacked = w_ifl[IF_FINSENT] && (t_una == t_wrq + 32'd1);
                    if (t_finacked) begin
                        if (t_st == ST_FW1) begin t_st = ST_FW2; t_rto = 0; end
                        else if (t_st == ST_CLOSING) begin t_st = ST_TIME_WAIT; t_rto = 0; end
                        else if (t_st == ST_LAST_ACK) begin
                            t_st = ST_CLOSED; t_ifl = 0; t_rto = 0; t_vfl = t_vfl | (6'd1 << VF_CLOSED);
                        end
                    end
                    if (r_plen != 0) begin
                        t_ifl[IF_ACK] = 1;                               // also duplicate ACK if dropped
                        if (lk_accept && r_seq == w_rcv &&
                            (t_st == ST_EST || t_st == ST_FW1 || t_st == ST_FW2)) begin
                            t_rcv = w_rcv + {16'd0, r_plen}; t_ifl[IF_GOT] = 1;
                        end
                    end
                    if (r_finf && (t_st == ST_EST || t_st == ST_FW1 || t_st == ST_FW2) &&
                        (r_seq + {16'd0, r_plen} == t_rcv)) begin
                        t_rcv = t_rcv + 32'd1; t_vfl = t_vfl | (6'd1 << VF_FIN); t_ifl[IF_ACK] = 1;
                        t_finr = 1;
                        if (t_st == ST_EST) t_st = ST_CLOSE_WAIT;
                        else if (t_st == ST_FW1) t_st = ST_CLOSING;
                        else t_st = ST_TIME_WAIT;
                    end else if (r_finf && t_st == ST_TIME_WAIT) begin
                        t_ifl[IF_ACK] = 1;                               // our ACK of their FIN was lost
                    end
                    if (t_st == ST_TIME_WAIT) t_idle = TW_MS;
                    else if (t_st != ST_CLOSED) t_idle = t_ifl[IF_GOT] ? idle_ka_ms : idle_new_ms;
                end
            end
            w_st <= t_st; w_una <= t_una; w_nxt <= t_nxt; w_max <= t_max; w_rcv <= t_rcv;
            w_pwnd <= t_pwnd; w_pws <= t_pws; w_ewnd <= t_ewnd; w_pmss <= t_pmss;
            w_rto <= t_rto; w_retry <= t_retry; w_idle <= t_idle; w_ifl <= t_ifl; w_vfl <= t_vfl;
            w_finr <= t_finr;
            if (t_init) begin w_init <= 1; w_rd16 <= t_rd16; w_wr16 <= wr16[cs]; end
            if (t_sp) begin
                if (sp_pend) cnt_sp_drop <= cnt_sp_drop + 24'd1;
                else begin
                    sp_pend <= 1; sp_ip <= r_src; sp_sport <= r_dport; sp_dport <= r_sport;
                    sp_seq <= t_sp_seq; sp_ack <= t_sp_ack; sp_flags <= t_sp_flags;
                    sp_opt <= 0; sp_src <= 0; sp_len <= 0;
                end
            end
            e_state <= E_STORE;
        end
        // ---- no matching slot: listen, busy responder or RST
        E_PNEW: begin
            t_sp = 0; t_alloc = 0; t_aslot = 0; t_aws = 0;
            t_sp_seq = 0; t_sp_ack = 0; t_sp_flags = 0; t_sp_opt = 0; t_sp_src = 0; t_sp_len = 0;
            t_cookie = busy_cookie(r_src, r_sport, r_dport, secret);
            t_ofs = r_ack - (t_cookie + 32'd1);
            if (r_rstf) begin
                // never answer a RST
            end else if (r_syn && !r_ackf &&
                         ((r_dport == http_port && listen_http) || (r_dport == iperf_port && listen_iperf))) begin
                if (r_dport == http_port && listen_http && free_http_any) begin
                    t_alloc = 1; t_aslot = free_http_idx;
                end else if (r_dport == iperf_port && listen_iperf && r_dport != http_port && slot_free[CTRL_SLOT]) begin
                    t_alloc = 1; t_aslot = CTRL_SLOT;
                end else if (r_dport == iperf_port && listen_iperf && data_expect && slot_free[DATA_SLOT] &&
                             sh_st[CTRL_SLOT] == ST_EST && r_src == lk_ctrl_ip) begin
                    t_alloc = 1; t_aslot = DATA_SLOT; t_aws = r_ws_present;
                end else begin
                    // busy: SYN-ACK with a cookie ISN, nothing stored
                    t_sp = 1; t_sp_seq = t_cookie; t_sp_ack = r_seq + 32'd1;
                    t_sp_flags = F_SYN | F_ACK; t_sp_opt = 1;
                end
            end else if (r_ackf && !r_syn &&
                         ((r_dport == http_port && listen_http) || (r_dport == iperf_port && listen_iperf))) begin
                // a segment of a busy (stateless) connection, recognised by its ACK of our cookie
                t_sp_len = (r_dport == http_port) ? BUSY_LEN11 : 11'd1;
                if (t_ofs == 32'd0) begin
                    if (r_plen != 0 || r_finf) begin                  // request arrived: answer + FIN
                        t_sp = 1; t_sp_seq = t_cookie + 32'd1;
                        t_sp_ack = r_seq + {16'd0, r_plen} + {31'd0, r_finf};
                        t_sp_flags = F_ACK | F_PSH | F_FIN;
                        t_sp_src = (r_dport == http_port) ? 2'd1 : 2'd2;
                    end
                end else if (t_ofs == {21'd0, t_sp_len} || t_ofs == {21'd0, t_sp_len} + 32'd1) begin
                    t_sp_len = 0;
                    if (r_plen != 0 || r_finf) begin                  // their FIN or late data: ACK it
                        t_sp = 1; t_sp_seq = r_ack;
                        t_sp_ack = r_seq + {16'd0, r_plen} + {31'd0, r_finf};
                        t_sp_flags = F_ACK;
                    end
                end else begin
                    t_sp_len = 0;
                    t_sp = 1; t_sp_seq = r_ack; t_sp_ack = 0; t_sp_flags = F_RST;
                    cnt_rx_noslot <= cnt_rx_noslot + 24'd1;
                end
            end else begin
                // closed port or unknown connection: RFC 793 reset
                t_sp_len = 0; t_sp = 1;
                if (r_ackf) begin t_sp_seq = r_ack; t_sp_ack = 0; t_sp_flags = F_RST; end
                else begin
                    t_sp_seq = 0; t_sp_flags = F_RST | F_ACK;
                    t_sp_ack = r_seq + {16'd0, r_plen} + {31'd0, r_syn} + {31'd0, r_finf};
                end
                cnt_rx_noslot <= cnt_rx_noslot + 24'd1;
            end

            if (t_sp) begin
                if (sp_pend) cnt_sp_drop <= cnt_sp_drop + 24'd1;
                else begin
                    sp_pend <= 1; sp_ip <= r_src; sp_sport <= r_dport; sp_dport <= r_sport;
                    sp_seq <= t_sp_seq; sp_ack <= t_sp_ack; sp_flags <= t_sp_flags;
                    sp_opt <= t_sp_opt; sp_src <= t_sp_src; sp_len <= t_sp_len;
                end
            end
            if (t_alloc) begin
                t_iss = lfsr ^ {lfsr[15:0], lfsr[31:16]} ^ secret;
                cs <= t_aslot; op <= OP_PROC;
                w_st <= ST_SYN_RCVD; w_pip <= r_src; w_pport <= r_sport; w_lport <= r_dport;
                w_una <= t_iss; w_nxt <= t_iss; w_max <= t_iss; w_rcv <= r_seq + 32'd1;
                w_pwnd <= r_wnd;
                w_pws <= (t_aws && r_ws_present) ? r_ws : 4'd0;
                w_ewnd <= sat_window(r_wnd, 4'd0);                    // SYN window is never scaled
                w_pmss <= (r_mss != 0) ? r_mss : 16'd536;
                w_rto <= 0; w_retry <= 0; w_idle <= idle_new_ms; w_retx <= 0;
                w_ifl <= (8'd1 << IF_SYN) | (t_aws ? (8'd1 << IF_OURWS) : 8'd0);
                w_vfl <= 0; w_finr <= 0;
                w_init <= 1; w_rd16 <= r_seq[15:0] + 16'd1; w_wr16 <= t_iss[15:0] + 16'd1;
                cnt_accept <= cnt_accept + 24'd1;
                e_state <= E_STORE;
            end else begin
                proc_ack_t <= proc_req_t; e_state <= E_IDLE;
            end
        end
        // ------------------------------------------------------------------ GD32 command
        E_C1: begin
            cmd_pend <= 0;
            case (c_code)
            C_CLOSE:
                if (w_st == ST_SYN_RCVD || w_st == ST_EST || w_st == ST_CLOSE_WAIT) begin
                    w_ifl <= w_ifl | (8'd1 << IF_FINQ);
                    wc16_v[cs*16 +: 16] <= wr16[cs];        // CLOSE commits everything pushed
                end
            C_ABORT:
                if (w_st == ST_SYN_SENT) begin
                    w_st <= ST_CLOSED; w_ifl <= 0; w_rto <= 0; w_vfl <= w_vfl | (6'd1 << VF_CLOSED);
                end else if (w_st != ST_CLOSED) begin
                    w_ifl <= w_ifl | (8'd1 << IF_RSTQ); w_vfl <= w_vfl | (6'd1 << VF_TIMEOUT);
                end
            C_CONNECT:
                if (w_st == ST_CLOSED && w_vfl == 0) begin
                    t_iss = lfsr ^ {lfsr[15:0], lfsr[31:16]} ^ secret;
                    w_st <= ST_SYN_SENT; w_pip <= c_ip; w_pport <= c_port; w_lport <= c_lport;
                    w_una <= t_iss; w_nxt <= t_iss; w_max <= t_iss; w_rcv <= 0;
                    w_pwnd <= 0; w_pws <= 0; w_ewnd <= 0; w_pmss <= 16'd536;
                    w_rto <= 0; w_retry <= 0; w_idle <= idle_new_ms; w_retx <= 0;
                    w_ifl <= (8'd1 << IF_SYN) | (8'd1 << IF_ACTIVE) | ((cs == DATA_SLOT) ? (8'd1 << IF_OURWS) : 8'd0);
                    w_init <= 1; w_rd16 <= 0; w_wr16 <= t_iss[15:0] + 16'd1; w_finr <= 0;
                end
            C_ACKEV: begin
                w_vfl <= 0;
                if (w_st == ST_CLOSED) w_ifl <= 0;
            end
            C_SELECT: begin
                win_slot <= cs; win_state <= w_st; win_peer_ip <= w_pip; win_peer_port <= w_pport;
                win_local_port <= w_lport; win_snd_una <= w_una; win_snd_nxt <= w_nxt;
                win_rcv_nxt <= w_rcv; win_peer_wnd <= w_pwnd; win_peer_ws <= w_pws;
                win_peer_mss <= w_pmss; win_retx <= w_retx; win_our_ws <= w_ifl[IF_OURWS];
            end
            C_FP_HANDOFF:
                if (cs == DATA_SLOT && w_st == ST_EST) begin w_st <= ST_FASTPATH; w_rto <= 0; end
            C_FP_RESUME:
                if (w_st == ST_FASTPATH) begin
                    w_st <= ST_EST; w_una <= fp_snd_nxt; w_nxt <= fp_snd_nxt; w_max <= fp_snd_nxt;
                    w_rcv <= fp_rcv_nxt; w_ifl <= w_ifl | (8'd1 << IF_ACK); w_idle <= idle_ka_ms;
                    w_rto <= 0; w_retry <= 0;
                    w_init <= 1; w_rd16 <= fp_rcv_nxt[15:0]; w_wr16 <= fp_snd_nxt[15:0]; w_finr <= 0;
                end
            default: ;
            endcase
            e_state <= E_STORE;
        end
        // ------------------------------------------------------------------ 1 ms timer scan
        E_S1: begin
            t_st = w_st; t_ifl = w_ifl; t_vfl = w_vfl; t_idle = w_idle; t_rto = w_rto;
            t_retry = w_retry; t_nxt = w_nxt; t_retx = w_retx;
            if (w_st != ST_CLOSED && w_st != ST_FASTPATH && !(tx_busy && d_src == 2'd0 && d_slot == cs)) begin
                // idle timer
                if (w_idle != 0) begin
                    t_idle = w_idle - 16'd1;
                    if (w_idle == 16'd1) begin
                        if (w_st == ST_TIME_WAIT) begin
                            t_st = ST_CLOSED; t_ifl = 0; t_vfl = t_vfl | (6'd1 << VF_CLOSED);
                        end else if (w_st == ST_SYN_RCVD && !w_ifl[IF_ACTIVE]) begin
                            t_st = ST_CLOSED; t_ifl = 0; t_vfl = 0;            // half-open: free silently
                        end else if (w_st == ST_SYN_SENT) begin
                            t_st = ST_CLOSED; t_ifl = 0; t_vfl = t_vfl | (6'd1 << VF_TIMEOUT) | (6'd1 << VF_CLOSED);
                        end else begin
                            t_ifl[IF_RSTQ] = 1; t_vfl = t_vfl | (6'd1 << VF_TIMEOUT);
                        end
                    end
                end
                // retransmission timer
                if (w_rto != 0 && t_st != ST_CLOSED) begin
                    t_rto = w_rto - 16'd1;
                    if (w_rto == 16'd1) begin
                        if (w_retry == rto_max_retries) begin
                            if (w_st == ST_SYN_RCVD && !w_ifl[IF_ACTIVE]) begin
                                t_st = ST_CLOSED; t_ifl = 0; t_vfl = 0;
                            end else if (w_st == ST_SYN_SENT) begin
                                t_st = ST_CLOSED; t_ifl = 0; t_vfl = t_vfl | (6'd1 << VF_TIMEOUT) | (6'd1 << VF_CLOSED);
                            end else begin
                                t_ifl[IF_RSTQ] = 1; t_vfl = t_vfl | (6'd1 << VF_TIMEOUT);
                            end
                        end else begin
                            t_retry = w_retry + 3'd1;
                            t_rto = ((rto_init_ms << t_retry) > 32'hFFFF) ? 16'hFFFF : (rto_init_ms << t_retry);
                            t_nxt = w_una;                                     // go-back-N
                            if (w_st == ST_SYN_SENT || w_st == ST_SYN_RCVD) t_ifl[IF_SYN] = 1;
                            if (w_retx != 8'hFF) t_retx = w_retx + 8'd1;
                            cnt_retx <= cnt_retx + 24'd1;
                        end
                    end
                end
            end
            w_st <= t_st; w_ifl <= t_ifl; w_vfl <= t_vfl; w_idle <= t_idle; w_rto <= t_rto;
            w_retry <= t_retry; w_nxt <= t_nxt; w_retx <= t_retx;
            e_state <= E_STORE;
        end
        // ------------------------------------------------------------------ transmit selection
        E_TSEL: begin
            if (cs_need) begin
                op <= OP_TX; rr <= cs + 3'd1; e_state <= E_LOAD;
            end else if (cnt8 == 4'd7) begin
                e_state <= E_IDLE;
            end else begin
                cnt8 <= cnt8 + 4'd1; cs <= cs + 3'd1;
            end
        end
        E_TB1: begin
            t_wrq   = w_una + cs_wdiff32;
            t_avail = seq_lt(w_nxt, t_wrq) ? (t_wrq[10:0] - w_nxt[10:0]) : 11'd0;
            t_room  = ({21'd0, w_ewnd} > (w_nxt - w_una)) ? (w_ewnd - (w_nxt[10:0] - w_una[10:0])) : 11'd0;
            t_lim   = (w_pmss < {5'd0, MSS_TX11}) ? w_pmss[10:0] : MSS_TX11;
            t_len   = t_avail;
            if (t_room < t_len) t_len = t_room;
            if (t_lim  < t_len) t_len = t_lim;
            tb_len <= t_len;
            e_state <= E_TB2;
        end
        E_TB2: begin
            t_wrq  = w_una + cs_wdiff32;
            t_free = 16'd512 - (w_rcv[15:0] - rd16[cs]) + {15'd0, w_finr};          // FIN is not ring data
            if (t_free > 16'd512) t_free = 16'd512;
            d_slot <= cs; d_src <= 2'd0; d_ip <= w_pip; d_sport <= w_lport; d_dport <= w_pport;
            d_mss <= (cs == DATA_SLOT) ? MSS_ADV_DATA : MSS_ADV; d_ws <= DATA_WS; d_len <= 0;
            d_opt <= 2'd0;
            d_wnd <= w_ifl[IF_OURWS] ? (t_free >> DATA_WS) : t_free;
            d_ack <= w_rcv;
            if (w_ifl[IF_RSTQ]) begin
                d_seq <= w_nxt; d_flags <= F_RST | F_ACK; d_ack <= w_rcv;
                w_st <= ST_CLOSED; w_ifl <= 0; w_rto <= 0; w_vfl <= w_vfl | (6'd1 << VF_CLOSED);
                cnt_rst_tx <= cnt_rst_tx + 24'd1;
            end else if (w_ifl[IF_SYN]) begin
                d_seq <= w_una; d_wnd <= t_free;                       // SYN windows are unscaled
                d_opt <= w_ifl[IF_OURWS] ? 2'd2 : 2'd1;
                if (w_st == ST_SYN_SENT) begin d_flags <= F_SYN; d_ack <= 0; end
                else d_flags <= F_SYN | F_ACK;
                w_nxt <= w_una + 32'd1;
                if (seq_lt(w_max, w_una + 32'd1)) w_max <= w_una + 32'd1;
                w_ifl <= w_ifl & ~((8'd1 << IF_SYN) | (8'd1 << IF_ACK));
                if (w_rto == 0) w_rto <= rto_init_ms << w_retry;
            end else begin
                t_fin = w_ifl[IF_FINQ] && send_capable(w_st) && (w_nxt + {21'd0, tb_len} == t_wrq);
                d_seq <= w_nxt; d_len <= tb_len;
                d_flags <= F_ACK | ((tb_len != 0) ? F_PSH : 8'd0) | (t_fin ? F_FIN : 8'd0);
                w_nxt <= w_nxt + {21'd0, tb_len} + {31'd0, t_fin};
                if (seq_lt(w_max, w_nxt + {21'd0, tb_len} + {31'd0, t_fin}))
                    w_max <= w_nxt + {21'd0, tb_len} + {31'd0, t_fin};
                if ((tb_len != 0 || t_fin) && w_rto == 0) w_rto <= rto_init_ms << w_retry;
                if (tb_len != 0) w_idle <= idle_ka_ms;
                t_ifl = w_ifl; t_ifl[IF_ACK] = 0;
                t_st = w_st;
                if (t_fin) begin
                    t_ifl[IF_FINSENT] = 1;
                    if (w_st == ST_EST) t_st = ST_FW1;
                    else if (w_st == ST_CLOSE_WAIT) t_st = ST_LAST_ACK;
                end
                w_ifl <= t_ifl; w_st <= t_st;
            end
            d_req_t <= ~d_req_t;
            e_state <= E_STORE;
        end
        // ------------------------------------------------------------------ write back
        E_STORE: begin
            a_st[cs] <= w_st; a_pip[cs] <= w_pip; a_pport[cs] <= w_pport; a_lport[cs] <= w_lport;
            a_una[cs] <= w_una; a_nxt[cs] <= w_nxt; a_max[cs] <= w_max; a_rcv[cs] <= w_rcv;
            a_pwnd[cs] <= w_pwnd; a_pws[cs] <= w_pws; a_ewnd[cs] <= w_ewnd; a_pmss[cs] <= w_pmss;
            a_rto[cs] <= w_rto; a_retry[cs] <= w_retry; a_idle[cs] <= w_idle; a_ifl[cs] <= w_ifl;
            a_retx[cs] <= w_retx;
            sh_st[cs] <= w_st; sh_vfl[cs] <= w_vfl; sh_finq[cs] <= w_ifl[IF_FINQ]; sh_finr[cs] <= w_finr;
            sh_una16[cs] <= w_una[15:0]; sh_rcv16[cs] <= w_rcv[15:0];
            if (w_init) begin
                // overrides a same-cycle GD32 push/pop increment (the slot is new)
                wr16[cs] <= w_wr16; wc16_v[cs*16 +: 16] <= w_wr16; rd16[cs] <= w_rd16;
                sh_una16[cs] <= w_una[15:0];
            end
            case (op)
            OP_PROC: begin proc_ack_t <= proc_req_t; e_state <= E_IDLE; end
            OP_SCAN: if (cs == 3'd7) begin scan_pending <= 0; e_state <= E_IDLE; end
                     else begin cs <= cs + 3'd1; e_state <= E_LOAD; end
            default: e_state <= E_IDLE;
            endcase
        end
        default: e_state <= E_IDLE;
        endcase
    end
end

endmodule
