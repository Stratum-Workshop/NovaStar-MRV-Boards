// MRV308_Rebuild line-rate iperf3 data path (docs/01 §5, docs/03 §2.8). Verilog-2001.
//
// STATUS: written offline 2026-12-03. 2026-12-04: tb_fast_path PASS (342 checks) in Icarus Verilog 13.0; synthesizes in HqFPGA 3.0.5 (-infer_rom off). Not yet on hardware.
// 2026-12-05 LE cut (docs/01 §8.7): checksums summed sequentially / byte-wise with a deferred
// end-around carry, µs age timers instead of timestamp subtractors, narrower jitter, credit and
// UDP-loss arithmetic. tb_fast_path PASS (345 checks, odd-length datagrams added).
// 2026-12-05 LE cut #4/#5 + timing closure (07 audit finding 1): RX header checks folded into one
// running byte comparator (p_match), end of frame split into a registered check stage and an
// action stage (e_*), jitter computed by a 4-state sequencer, RX->TX mailbox carries only the
// armed mode's fields (76 bit), TX decisions use registered terms (*_r) with a 4-cycle hold
// after each state change, and the TX byte stream leaves through an output register (o_*).
// TX decisions are therefore delayed by up to ~6 tx_clk cycles, never stale.
// tb_fast_path PASS (362 checks). Place and route in progress; not yet on hardware.
//
// One iperf3 data stream (-P 1) runs here at 125 MHz x 8 bit beside the MAC, because the
// 62.5 MHz x 8-bit slow path cannot exceed 500 Mbit/s. Modes (cfg_mode):
//   1 TCP sink    peer -> board data; in-order check, checksum check, ACK generation
//   2 TCP source  board -> peer; MSS segments of zeros, window/cap limited, go-back-N on
//                 3 duplicate ACKs or RTO; payload = f(nothing), so NO retransmit buffer
//   3 UDP sink    iperf3 datagram header parsed: loss / out-of-order like iperf3, RFC 1889 jitter
//   4 UDP source  iperf3 datagrams (sec, usec, pcount), token-bucket rate, UDP checksum 0
//
// Clock domains
//   rx_clk  (PHY RXC)  : delay line + classifier + parser + sink statistics
//   tx_clk  (gtx_clk)  : frame arbiter + generator + TCP source state
//   core_clk           : register-file side: configuration, control, status capture
// Configuration is quasi-static: it must be written BEFORE cfg_enable rises and kept until
// it falls (constrain cfg_* -> rx/tx registers as false paths). All dynamic crossings use
// toggle handshakes with 2-flop synchronisers.
//
// GD32 sequence (docs/03 §2.8): tcp_engine SELECT slot 7 -> write cfg_* -> FP_HANDOFF ->
// cfg_enable=1 -> iperf3 TEST_START... -> cfg_stop pulse -> wait st_state==STOPPED ->
// read results -> tcp_engine FP_RESUME(st_snd_max, st_rcv_nxt) -> cfg_enable=0.
//
// Diversion: only segments of the armed 4-tuple WITHOUT SYN/FIN/RST/URG are removed from
// the slow-path stream (UDP: all datagrams of the 4-tuple). Everything else is forwarded
// unchanged after a fixed 56-cycle delay. A RST of the 4-tuple also stops the fast path.
module fast_path #(
    parameter [31:0] RTO_MIN_US   = 32'd20000,
    parameter [31:0] RTO_MAX_US   = 32'd1000000,
    parameter [7:0]  RTO_MAX_CNT  = 8'd6,
    parameter [31:0] ACK_DELAY_US = 32'd100,
    parameter [31:0] DRAIN_MAX_US = 32'd1000000,
    parameter [6:0]  CYC_PER_US   = 7'd125,
    parameter [6:0]  DL_THRESH    = 7'd56          // delay-line occupancy before output
)(
    // ------------------------------------------------ core domain (register file)
    input  wire        core_clk,
    input  wire        core_rst,
    input  wire        cfg_enable,                 // level
    input  wire        cfg_stop,                   // 1-cycle pulse
    input  wire [2:0]  cfg_mode,
    input  wire [47:0] cfg_local_mac, cfg_peer_mac,
    input  wire [31:0] cfg_local_ip, cfg_peer_ip,
    input  wire [15:0] cfg_local_port, cfg_peer_port,
    input  wire [31:0] cfg_snd_nxt,                // slot 7 SND.NXT at handoff
    input  wire [31:0] cfg_rcv_nxt,                // slot 7 RCV.NXT at handoff
    input  wire [15:0] cfg_mss,                    // TCP source segment payload (<= 1460)
    input  wire [3:0]  cfg_peer_ws,
    input  wire        cfg_our_ws,                 // we advertised WS 7 (sink window 4 MiB)
    input  wire [15:0] cfg_peer_wnd,               // raw window from the slot
    input  wire [15:0] cfg_udp_len,                // UDP payload bytes, 16..1472
    input  wire [16:0] cfg_rate_q16,               // UDP source: bytes per tx_clk cycle, Q16; 0 = unlimited
    input  wire [23:0] cfg_win_cap,                // TCP source in-flight cap, bytes
    input  wire        cfg_pcount64,
    input  wire [31:0] cfg_max_ms,                 // hardware duration bound, 0 = none
    input  wire [31:0] cfg_udp_sec0,               // seconds value of the first UDP datagram
    input  wire        link_up,
    // status (LE cut 2026-12-05 #2): two statistics banks (stat_bank, stream_glue.v), one per
    // domain, in distributed RAM. Their views are read here asynchronously by word index; a
    // view changes only while st_refresh = 1 (the top drives it from the idle SPI chip select),
    // so the values are constant while the GD32 is reading. Word layout (40 bit each):
    //   RX bank: 0 rx_frames (diverted)  1 rx_ooo  2 rx_bad  3 udp_packets  4 udp_ooo
    //            5 rx_payload (in-order TCP / datagram payload bytes)  6 MAC RX frames
    //            7 MAC RX bytes (DA..FCS)  8 MAC FCS errors  9 MAC other errors  10 RX ring drops
    //            11 rcv_nxt  12 udp_lost  13 jitter_q16 (us * 65536)
    //   TX bank: 0 tx_frames  1 retx_segs  2 fast_retx  3 rto_events  4 tx_busy_cycles
    //            5 tx_payload (unique TCP / datagram payload bytes)  6 MAC TX frames
    //            7 MAC TX bytes (DA..FCS, padded)  8 {5'd0, state, 5'd0, stop_reason, 16'd0}
    //            9 snd_una  10 snd_max
    // Words 0-5 of both banks are zeroed when the fast path is armed; MAC words only at reset.
    // state: 0 idle, 1 running, 2 draining, 3 stopped. stop_reason: 1 host, 2 duration, 3 link,
    // 4 peer RST, 5 RTO, 6 disabled.
    input  wire        st_refresh,
    input  wire [3:0]  st_rx_addr, st_tx_addr,
    output wire [39:0] st_rx_word, st_tx_word,
    output wire        st_stopped,                 // state == stopped (synchronised to core_clk)
    // MAC RX error events (rx_clk pulses), counted in the RX bank
    input  wire        mac_rx_bad_fcs, mac_rx_bad_frame, mac_rx_drop,
    // ------------------------------------------------ rx domain
    input  wire        rx_clk,
    input  wire        rx_rst,
    input  wire [7:0]  s_rx_tdata,                 // from MAC RX (no backpressure)
    input  wire        s_rx_tvalid, s_rx_tlast, s_rx_tuser,
    output reg  [7:0]  m_rx_tdata = 0,             // to the slow-path RX async FIFO
    output wire        m_rx_tvalid,
    output reg         m_rx_tlast = 0,
    output reg         m_rx_tuser = 0,
    // ------------------------------------------------ tx domain
    input  wire        tx_clk,
    input  wire        tx_rst,
    input  wire [7:0]  s_slow_tdata,               // from the slow-path TX async FIFO (frame mode)
    input  wire        s_slow_tvalid, s_slow_tlast, s_slow_tuser,
    output wire        s_slow_tready,
    output wire [7:0]  m_tx_tdata,                 // to MAC TX (pads and appends FCS)
    output wire        m_tx_tvalid, m_tx_tlast, m_tx_tuser,
    input  wire        m_tx_tready
);

// 21-bit copies of the timeouts for the age timers (all defaults are < 2^21 us)
localparam [20:0] RTO_MIN21 = RTO_MIN_US, RTO_MAX21 = RTO_MAX_US, ACK_DELAY21 = ACK_DELAY_US,
                  DRAIN_MAX21 = DRAIN_MAX_US;
localparam [2:0] M_TCP_SINK = 3'd1, M_TCP_SRC = 3'd2, M_UDP_SINK = 3'd3, M_UDP_SRC = 3'd4;
localparam [2:0] S_IDLE = 3'd0, S_RUN = 3'd1, S_DRAIN = 3'd2, S_STOPPED = 3'd3;
localparam [2:0] R_HOST = 3'd1, R_DURATION = 3'd2, R_LINK = 3'd3, R_RST = 3'd4, R_RTO = 3'd5, R_DISABLED = 3'd6;

function seq_lt;
    input [31:0] a, b;
    reg [31:0] d;
    begin d = a - b; seq_lt = d[31]; end
endfunction


function [23:0] scale_wnd;                         // min(wnd << ws, 2^24-1)
    input [15:0] wnd; input [3:0] ws;
    reg [31:0] w;
    begin
        w = {16'd0, wnd} << ws;
        scale_wnd = (w > 32'h00FFFFFF) ? 24'hFFFFFF : w[23:0];
    end
endfunction

wire mode_tcp = (cfg_mode == M_TCP_SINK) || (cfg_mode == M_TCP_SRC);
wire mode_udp = (cfg_mode == M_UDP_SINK) || (cfg_mode == M_UDP_SRC);

// ============================================================================ core: control
reg stop_t = 0;                                    // toggles on each cfg_stop pulse
always @(posedge core_clk) if (cfg_stop) stop_t <= ~stop_t;

// ============================================================================ RX domain
reg [1:0] en_rx_s = 0;
always @(posedge rx_clk) en_rx_s <= {en_rx_s[0], cfg_enable};
wire en_rx = en_rx_s[1];
reg  en_rx_q = 0;

// ---- microsecond counter (arrival time for jitter; only differences are used)
reg [6:0]  rx_pre = 0;
reg [23:0] us_rx = 0;                             // wraps every 16.7 s; only differences are used
always @(posedge rx_clk) begin
    if (rx_pre == CYC_PER_US - 7'd1) begin rx_pre <= 0; us_rx <= us_rx + 24'd1; end
    else rx_pre <= rx_pre + 7'd1;
end

// ---- delay line: 64 x {tuser, tlast, data}
reg [9:0] dl [0:63];
reg [5:0] dl_w = 0, dl_r = 0;
reg [6:0] dl_cnt = 0;
reg [6:0] dl_lasts = 0;                            // tlast beats currently stored
// per-frame forward decisions, in frame order (1 = forward to slow path)
reg [3:0] dec_fifo = 0;
reg [2:0] dec_w = 0, dec_r = 0;
wire      dec_empty = (dec_w == dec_r);
wire      dec_head  = dec_empty ? 1'b1 : dec_fifo[dec_r[1:0]];

// timing closure round 4: the read decision uses registered flags of the two counts, computed
// from their next values, so dl_rd is one LUT and the counter update starts from it.
reg        dl_nz = 1'b0, dl_ge = 1'b0, dl_lnz = 1'b0;   // dl_cnt != 0, dl_cnt >= DL_THRESH, dl_lasts != 0
wire       dl_rd     = dl_nz && (dl_ge || dl_lnz);
wire [9:0] dl_q      = dl[dl_r];                   // distributed RAM (RAM16X4D), async read
// Round 4: a 1-bit copy of the tlast column is read at the NEXT read address (dl_r + 1 after a
// read, else dl_r) and registered, with a bypass for the entry written in the same cycle, so
// dl_qlast = dl[dl_r][8] always holds and the tlast count no longer waits for the RAM read.
reg        dl_l [0:63];
reg  [5:0] dl_r1 = 6'd1;                           // dl_r + 1
reg        dl_qlast = 1'b0;
wire [6:0] dl_cnt_n   = dl_cnt + (s_rx_tvalid ? 7'd1 : 7'd0) - (dl_rd ? 7'd1 : 7'd0);
wire [6:0] dl_lasts_n = dl_lasts + ((s_rx_tvalid && s_rx_tlast) ? 7'd1 : 7'd0) - ((dl_rd && dl_qlast) ? 7'd1 : 7'd0);
wire [5:0] dl_r_nx    = dl_rd ? dl_r1 : dl_r;
reg        o_valid = 0, o_fwd = 1;
assign m_rx_tvalid = o_valid && o_fwd;

// ---- parser state (input side, undelayed)
reg [10:0] ix = 0;
// hx (timing closure round 3, 2026-12-05): header byte index saturating at 63. The header
// decodes (expected bytes, field captures, checksum ranges) use these 6 bits instead of the
// 11-bit ix, which only feeds the L4 checksum end compare, the frame length and rx_bw.
reg [5:0]  hx = 0;
// The armed tuple is compared byte by byte as the header passes (LE cut 2026-12-05 #4: no
// 18-byte capture and 144-bit compare). p_match = every checked byte so far was as expected.
reg        p_match = 0;
reg [15:0] p_iplen = 0;
reg [7:0]  p_proto = 0, p_frag_hi = 0;
reg        p_frag_ok = 0;
// bytes 38-41, 42-45, 46-49 are captured once and read as TCP or UDP/iperf3 fields (LE cut
// 2026-12-05 #3): TCP seq / UDP {length, checksum}; TCP ack / iperf3 sec; TCP {doff, flags,
// window} / iperf3 usec
reg [31:0] p_w38 = 0, p_w42 = 0, p_w46 = 0, p_pc = 0;
wire [31:0] p_seq = p_w38, p_ack = p_w42, p_sec = p_w42, p_usec = p_w46;
wire [15:0] p_udplen = p_w38[31:16], p_udpcsum = p_w38[15:0], p_wnd = p_w46[15:0];
wire [3:0]  p_doff = p_w46[31:28];
// one's-complement sums with a deferred end-around carry (bit 16 is added back in the next
// step), so no fold adders are needed (LE cut 2026-12-05); see csum_ok
reg [16:0] ip_sum = 0, l4_sum = 0;
reg        p_fast = 0, p_rst = 0, p_user = 0, p_decided = 0;
reg [10:0] p_flen = 0;
reg        eof = 0;                                // one cycle after tlast: sums are final

reg  [15:0] l4_end = 0;                            // first index after the IP datagram (from byte 18)
// expected bytes: destination MAC = ours, EtherType IPv4, version/IHL 0x45, source IP = peer,
// destination IP = ours, source port = peer, destination port = ours; other bytes unchecked.
// Timing closure 2026-12-05 (2): rx_exp / rx_chk are registered one byte ahead (exp_n is the
// expectation for index ix + 1), and ix_z registers ix == 0, so the per-byte compare starts at
// flip-flops instead of an 11-bit index decode.
// Round 4: the expected bytes come from a shift register (ex_sr[39:32] = expectation for byte
// hx + 1) that is loaded at the start of each checked region (MAC bytes 1-5 at tlast / between
// frames, EtherType + version at byte 12, peer IP at 26, local IP at 30, ports at 34) and shifts
// one byte per beat, instead of a 21-way byte multiplexer on hx. The loads use strobes
// registered one byte ahead (ex_ld*). Only the 1-bit check flag is still decoded from hx.
reg  [39:0] ex_sr = 0;
reg         ex_ldc = 0, ex_ldp = 0, ex_ldl = 0, ex_ldt = 0;   // next beat is hx = 10 / 24 / 28 / 32
reg        chk_n;
always @* begin
    case (hx)                                          // byte hx + 1 is checked
        6'd0, 6'd1, 6'd2, 6'd3, 6'd4, 6'd11, 6'd12, 6'd13,
        6'd25, 6'd26, 6'd27, 6'd28, 6'd29, 6'd30, 6'd31, 6'd32,
        6'd33, 6'd34, 6'd35, 6'd36: chk_n = 1'b1;
        default:                    chk_n = 1'b0;
    endcase
end
reg  [7:0] rx_exp = 0;                             // expectation for byte ix
reg        rx_chk = 1'b1, ix_z = 1'b1;             // ix_z: ix == 0
reg        ix_47 = 1'b0, ix_lt47 = 1'b1;           // ix == 47, ix < 47 (registered alongside ix)
wire        tuple_ok = en_rx && p_match && p_frag_ok;     // complete from byte 38 on
// decision on byte 47 (TCP flags); s_rx_tdata is that byte
wire        dec_tcp   = tuple_ok && (p_proto == 8'd6) && mode_tcp;
wire        dec_udp   = tuple_ok && (p_proto == 8'd17) && mode_udp;
wire        dec_fast  = (dec_tcp && ((s_rx_tdata & 8'h27) == 8'h00)) || dec_udp;   // no FIN/SYN/RST/URG

// ---- sink / source statistics (rx domain); counters are events into the RX bank
reg [31:0] rx_rcv_nxt = 0;
reg [15:0] rx_ev = 0;                              // RX bank events (one-cycle pulses)
reg [15:0] rx_mac_amt = 0;
reg [15:0] mrx_len = 0;                            // MAC RX frame byte counter
reg [7:0]  rx_ack_req = 0;                         // TCP sink: ACK requests (count, 8 bit wraps)
reg        rx_seg_par = 0;                         // every second in-order segment requests an ACK
// TCP source: newest ACK and raw window from the peer; the window is scaled on the TX side
// (LE cut 2026-12-05 #4: no separate scaled copies)
reg [31:0] rx_last_ack = 0;
reg [15:0] rx_last_wnd = 0;
// rx_ack_req, rx_dup, rx_ack_seen and rx_rst_cnt are FREE-RUNNING event counters, never
// reset on arm: the TX side only uses differences against a base it captures, so it cannot
// act on a stale value from a previous test. rx_epoch tags which arm the other values belong to.
reg [7:0]  rx_dup = 0, rx_ack_seen = 0;           // 8 bit (LE cut 2026-12-05 #3)
reg [7:0]  rx_rst_cnt = 0;
reg [3:0]  rx_epoch = 0;
reg [31:0] rx_udp_hi = 0, rx_udp_lost = 0;
// jitter (LE cut 2026-12-05 #4): J is kept in Q4 (us * 16, 20 bit) and reported as Q16. The
// relative transit time t = arrival - usec (24 bit) is formed when the frame ends, so neither
// the arrival time nor (sec, usec) of a datagram is copied. D is formed only when the sender
// gap is <= 1 s, so |D| < 2^23 unless the transit time jumps by more than 8 s; |D| is clamped
// to 65535 us anyway.
reg  [19:0] j_q4 = 0;
wire [31:0] rx_jit = {j_q4, 12'd0};
reg  [2:0]  j_state = 0;
reg         j_have = 0, j_g1 = 0, j_gle1 = 0, j_hv = 0;
reg  [23:0] j_t = 0, j_pt = 0, j_d = 0;
reg  [15:0] j_psec = 0;                            // 16 bit: only the gap (<= 1 s) matters
wire [15:0] j_gap = p_sec[15:0] - j_psec;
wire        j_neg = j_d[23];
wire [23:0] j_m   = j_d ^ {24{j_neg}};             // |D|, or |D| - 1 if D < 0
wire [15:0] j_mag = (j_m[23:16] != 8'd0) ? 16'hFFFF : j_m[15:0];
wire [20:0] j_df  = {1'b0, j_d[19:0]} - {1'b0, j_q4};          // |D| - J, Q4 (j_d = |D| Q4 in state 4)

// TCP payload length and header check from one subtractor (its borrow = header too long)
wire [6:0]  tcp_hlen = {1'b0, p_doff, 2'b00} + 7'd20;            // IP 20 + TCP doff * 4, <= 80
wire [16:0] tcp_pl17 = {1'b0, p_iplen} - {10'd0, tcp_hlen};
wire [15:0] tcp_plen = tcp_pl17[15:0];
wire        tcp_hdr_ok = (p_doff >= 4'd5) && !tcp_pl17[16];
wire [15:0] udp_plen = p_udplen - 16'd8;
wire        udp_hdr_ok = (p_udplen >= 16'd8) && (p_udplen <= p_iplen - 16'd20);
wire [32:0] pc_gap     = {1'b0, p_pc} + {1'b1, ~rx_udp_hi};     // p_pc - hi - 1, 33-bit
wire        pc_ahead   = !pc_gap[32];
wire        iperf_hdr  =(p_udplen >= (cfg_pcount64 ? 16'd24 : 16'd20));   // 8 + sec + usec + pcount
// Checksums are summed byte by byte: an even index is the high byte of its 16-bit word, an odd
// index the low byte, so a trailing odd byte needs no special case. The L4 sum also takes the
// pseudo header while the IP header passes (length at bytes 16-17, protocol at 23, addresses at
// 26..33; the -20 of the L4 length is the start value 0xFFEB, -20 in one's complement).
// One adder per sum instead of 8 + 2 folds (LE cut 2026-12-05).
wire [15:0] rx_bw    = ix[0] ? {8'h00, s_rx_tdata} : {s_rx_tdata, 8'h00};
// Timing closure round 4: the header byte strobes are registered one byte ahead, like rx_exp
// (h_* = "the next byte is byte k"; computed from hx = k - 1, all 0 after tlast), and the
// multi-byte fields are shifted in, so no capture enable decodes hx in the byte's own cycle.
reg         h_ip = 0, h_l4ip = 0, h_ge34 = 0, h_iplen = 0, h_l4end = 0, h_frhi = 0, h_frag = 0;
reg         h_proto = 0, h_w = 0, h_pc = 0;
wire        ip_in    = h_ip;
wire        l4_in_ip = h_l4ip;
wire        l4_in_l4 = h_ge34 && ({5'd0, ix} < l4_end);
// a deferred-carry sum s folds to 0xFFFF (a valid checksum) iff s = 0x0FFFF or s = 0x1FFFE
function csum_ok;
    input [16:0] s;
    begin csum_ok = (s[15:1] == 15'h7FFF) && (s[16] != s[0]); end
endfunction
wire        ip_ok    = csum_ok(ip_sum);
wire        l4_ok    = ((p_proto == 8'd17) && (p_udpcsum == 16'd0)) || csum_ok(l4_sum);
wire        frame_ok = p_fast && !p_user && ip_ok && l4_ok && ({5'd0, p_flen} >= l4_end) &&
                       (p_iplen >= 16'd28);
// End-of-frame checks, registered one cycle after eof (timing closure 2026-12-05); the actions
// one cycle later use only these and header fields that stay unchanged until the next frame's
// byte 38 (the next frame end is >= 60 cycles away). e_plen is also the RX bank payload amount.
reg        e_go = 0, e_rst = 0, e_fast = 0, e_bad = 0, e_seq_eq = 0, e_dup = 0, e_iperf = 0, e_ahead = 0;
reg [15:0] e_plen = 0;
reg [31:0] e_gap = 0;

always @(posedge rx_clk) begin
    en_rx_q <= en_rx;
    eof <= 0;
    rx_ev <= 16'd0;

    // ------------------------------------------------ MAC RX counters (MON-05), all frames
    if (s_rx_tvalid) begin
        mrx_len <= s_rx_tlast ? 16'd0 : mrx_len + 16'd1;
        if (s_rx_tlast && !s_rx_tuser) begin
            rx_ev[6] <= 1'b1; rx_ev[7] <= 1'b1; rx_mac_amt <= mrx_len + 16'd5;   // +1 last byte, +4 FCS
        end
    end
    if (mac_rx_bad_fcs) rx_ev[8] <= 1'b1;
    else if (mac_rx_bad_frame) rx_ev[9] <= 1'b1;
    if (mac_rx_drop) rx_ev[10] <= 1'b1;

    // ------------------------------------------------ delay line write / read
    if (s_rx_tvalid) begin
        dl[dl_w] <= {s_rx_tuser, s_rx_tlast, s_rx_tdata};
        dl_l[dl_w] <= s_rx_tlast;
        dl_w <= dl_w + 6'd1;
    end
    o_valid <= dl_rd;
    if (dl_rd) begin
        m_rx_tdata <= dl_q[7:0]; m_rx_tlast <= dl_q[8]; m_rx_tuser <= dl_q[9];
        o_fwd <= dec_head;
        dl_r <= dl_r + 6'd1; dl_r1 <= dl_r1 + 6'd1;
    end
    dl_cnt   <= dl_cnt_n;
    dl_lasts <= dl_lasts_n;
    dl_nz    <= (dl_cnt_n != 7'd0);
    dl_ge    <= (dl_cnt_n >= DL_THRESH);
    dl_lnz   <= (dl_lasts_n != 7'd0);
    dl_qlast <= (s_rx_tvalid && dl_w == dl_r_nx) ? s_rx_tlast : dl_l[dl_r_nx];
    if (dl_rd && dl_qlast && !dec_empty) dec_r <= dec_r + 3'd1;      // frame fully read out

    // ------------------------------------------------ parser
    if (s_rx_tvalid) begin
        ix <= s_rx_tlast ? 11'd0 : ix + 11'd1;
        hx <= s_rx_tlast ? 6'd0 : (&hx) ? hx : hx + 6'd1;   // saturates at 63
        ix_z <= s_rx_tlast;
        ix_47 <= !s_rx_tlast && (hx == 6'd46);
        ix_lt47 <= s_rx_tlast || (hx < 6'd46);
        h_ip    <= !s_rx_tlast && (hx >= 6'd13) && (hx <= 6'd32);
        h_l4ip  <= !s_rx_tlast && ((hx == 6'd15) || (hx == 6'd16) || (hx == 6'd22) || (hx >= 6'd25 && hx <= 6'd32));
        h_ge34  <= !s_rx_tlast && (hx >= 6'd33);
        h_iplen <= !s_rx_tlast && ((hx == 6'd15) || (hx == 6'd16));
        h_l4end <= !s_rx_tlast && (hx == 6'd17);
        h_frhi  <= !s_rx_tlast && (hx == 6'd19);
        h_frag  <= !s_rx_tlast && (hx == 6'd20);
        h_proto <= !s_rx_tlast && (hx == 6'd22);
        h_w     <= !s_rx_tlast && (hx >= 6'd37) && (hx <= 6'd48);
        h_pc    <= !s_rx_tlast && (cfg_pcount64 ? (hx >= 6'd53 && hx <= 6'd56) : (hx >= 6'd49 && hx <= 6'd52));
        ex_ldc <= !s_rx_tlast && (hx == 6'd9);
        ex_ldp <= !s_rx_tlast && (hx == 6'd23);
        ex_ldl <= !s_rx_tlast && (hx == 6'd27);
        ex_ldt <= !s_rx_tlast && (hx == 6'd31);
        if (s_rx_tlast) begin
            rx_exp <= cfg_local_mac[47:40]; rx_chk <= 1'b1; ex_sr <= cfg_local_mac[39:0];
        end else begin
            rx_exp <= ex_sr[39:32]; rx_chk <= chk_n;
            if      (ex_ldc) ex_sr <= {8'h08, 8'h00, 8'h45, 16'h0000};
            else if (ex_ldp) ex_sr <= {cfg_peer_ip, 8'h00};
            else if (ex_ldl) ex_sr <= {cfg_local_ip, 8'h00};
            else if (ex_ldt) ex_sr <= {cfg_peer_port, cfg_local_port, 8'h00};
            else             ex_sr <= {ex_sr[31:0], 8'h00};
        end
    end else if (ix_z) begin                          // between frames: follow the config
        rx_exp <= cfg_local_mac[47:40]; rx_chk <= 1'b1; ex_sr <= cfg_local_mac[39:0];
    end
    if (s_rx_tvalid) begin
        if (ix_z) begin
            ip_sum <= 0; l4_sum <= 17'h0FFEB; p_user <= 0; p_decided <= 0; p_fast <= 0; p_rst <= 0;
            p_frag_ok <= 0;
        end
        if (s_rx_tuser) p_user <= 1;
        p_match <= (ix_z || p_match) && (!rx_chk || (s_rx_tdata == rx_exp));
        // field captures (byte numbers): IP length 16-17, l4_end at 18, fragment 20-21, protocol 23
        if (h_iplen) p_iplen <= {p_iplen[7:0], s_rx_tdata};
        if (h_l4end) l4_end <= 16'd14 + p_iplen;
        if (h_frhi)  p_frag_hi <= s_rx_tdata;
        if (h_frag)  p_frag_ok <= ((p_frag_hi & 8'h3F) == 8'h00) && (s_rx_tdata == 8'h00);  // MF=0, offset 0
        if (h_proto) p_proto <= s_rx_tdata;
        // TCP fields at 38..49 (also captured for UDP frames, ignored there), shifted in MSB first
        if (h_w) {p_w38, p_w42, p_w46} <= {p_w38[23:0], p_w42, p_w46, s_rx_tdata};
        // iperf3 UDP pcount: 32-bit at payload 8..11 (bytes 50..53), 64-bit at 8..15 (low word 54..57)
        if (h_pc) p_pc <= {p_pc[23:0], s_rx_tdata};
        // IP header checksum: bytes 14..33
        if (ip_in) ip_sum <= {1'b0, ip_sum[15:0]} + {1'b0, rx_bw} + {16'd0, ip_sum[16]};
        // L4 checksum: pseudo header (above), then bytes 34 .. 14+iplen-1 (padding excluded)
        if (l4_in_ip || l4_in_l4) l4_sum <= {1'b0, l4_sum[15:0]} + {1'b0, rx_bw} + {16'd0, l4_sum[16]};
        // decision
        if (ix_47) begin
            p_decided <= 1; p_fast <= dec_fast;
            p_rst <= dec_tcp && s_rx_tdata[2];
            dec_fifo[dec_w[1:0]] <= !dec_fast; dec_w <= dec_w + 3'd1;
        end else if (s_rx_tlast && ix_lt47) begin
            dec_fifo[dec_w[1:0]] <= 1'b1; dec_w <= dec_w + 3'd1;          // short frame: forward
        end
        if (s_rx_tlast) begin p_flen <= ix + 11'd1; eof <= 1; j_t <= us_rx - {4'd0, p_usec[19:0]}; end
    end

    // ------------------------------------------------ end of frame, stage 1: register the checks
    e_go <= eof && en_rx;
    if (eof) begin
        e_rst    <= p_rst && tuple_ok && !p_user;
        e_fast   <= p_fast;
        e_bad    <= !frame_ok || (mode_tcp && !tcp_hdr_ok) || (mode_udp && !udp_hdr_ok);
        e_plen   <= mode_tcp ? tcp_plen : udp_plen;
        e_seq_eq <= (p_seq == rx_rcv_nxt);
        e_dup    <= (p_ack == rx_last_ack) && (tcp_plen == 16'd0) && (p_wnd == rx_last_wnd);
        e_iperf  <= iperf_hdr;
        e_ahead  <= pc_ahead; e_gap <= pc_gap[31:0];
    end

    // ------------------------------------------------ arm: initialise statistics
    // (RX bank words 0-5 are zeroed by the bank itself: clr = en_rx && !en_rx_q)
    if (en_rx && !en_rx_q) begin
        rx_epoch <= rx_epoch + 4'd1;
        rx_rcv_nxt <= cfg_rcv_nxt;
        rx_seg_par <= 0;
        rx_last_ack <= cfg_snd_nxt; rx_last_wnd <= cfg_peer_wnd;
        rx_udp_hi <= 0; rx_udp_lost <= 0; j_q4 <= 0; j_have <= 0;
    end else if (e_go && en_rx) begin
        // ------------------------------------------------ end of frame, stage 2: act
        if (e_rst) rx_rst_cnt <= rx_rst_cnt + 8'd1;
        if (e_fast) begin
            rx_ev[0] <= 1'b1;                                       // diverted frame
            if (e_bad)
                rx_ev[2] <= 1'b1;                                   // bad
            else if (cfg_mode == M_TCP_SINK) begin
                if (e_plen != 16'd0) begin
                    if (e_seq_eq) begin
                        rx_rcv_nxt <= rx_rcv_nxt + {16'd0, e_plen};
                        rx_ev[5] <= 1'b1;                           // payload (e_plen)
                        rx_seg_par <= ~rx_seg_par;
                        if (rx_seg_par) rx_ack_req <= rx_ack_req + 8'd1;   // every 2nd segment
                    end else begin
                        rx_ev[1] <= 1'b1;                           // out of order
                        rx_ack_req <= rx_ack_req + 8'd1;            // immediate duplicate ACK
                    end
                end
            end else if (cfg_mode == M_TCP_SRC) begin
                if (e_dup) rx_dup <= rx_dup + 8'd1;
                rx_last_ack <= p_ack; rx_last_wnd <= p_wnd;
                rx_ack_seen <= rx_ack_seen + 8'd1;
            end else if (cfg_mode == M_UDP_SINK) begin
                rx_ev[3] <= 1'b1;                                   // datagram
                rx_ev[5] <= 1'b1;                                   // payload (e_plen)
                if (e_iperf) begin
                    // iperf3 iperf_udp_recv() semantics (VERIFY against the pinned version)
                    // e_gap = pcount - hi - 1 (one adder); ahead: pcount >= hi + 1
                    //   ahead:  lost += gap, hi = pcount     else: ooo++, lost -= 1 if nonzero
                    if (e_ahead || rx_udp_lost != 0)
                        rx_udp_lost <= rx_udp_lost + (e_ahead ? e_gap : 32'hFFFFFFFF);
                    if (e_ahead) rx_udp_hi <= p_pc;
                    else rx_ev[4] <= 1'b1;                          // out of order
                    j_state <= 3'd1;
                end
            end
        end
    end

    // ------------------------------------------------ jitter (RFC 1889, as iperf3)
    // transit = arrival - sent; D = transit - previous transit; J += (|D| - J) / 16
    // sent deltas are formed from (sec, usec) differences, so no 32x20 multiply is needed;
    // a gap of more than one second restarts the reference instead of producing a spike.
    // t = arrival - usec; D = t - t_prev - (1 s if the second advanced); J += (|D| - J) / 16.
    // p_sec is read 3 cycles after the frame end, long before the next frame's byte 42.
    case (j_state)
    // timing closure round 3: the gap test is registered (j_gle1, j_hv) and decided in state 6
    3'd1: begin
        j_d <= j_t - j_pt; j_g1 <= j_gap[0]; j_gle1 <= (j_gap[15:1] == 15'd0); j_hv <= j_have;
        j_have <= 1; j_pt <= j_t; j_psec <= p_sec[15:0];
        j_state <= 3'd6;
    end
    // first datagram / gap > 1 s: the new reference is kept, no jitter update
    3'd6: j_state <= (!j_hv || !j_gle1) ? 3'd0 : 3'd2;
    3'd2: begin if (j_g1) j_d <= j_d - 24'd1000000; j_state <= 3'd3; end
    // timing closure (2): |D| (clamped, Q4) is registered before the subtraction
    3'd3: begin j_d <= {4'd0, j_mag, {4{j_neg}}}; j_state <= 3'd4; end
    3'd4: begin j_d <= {{3{j_df[20]}}, j_df}; j_state <= 3'd5; end
    3'd5: begin j_q4 <= j_q4 + {{3{j_d[20]}}, j_d[20:4]}; j_state <= 3'd0; end   // arithmetic >> 4
    default: ;                                         // 0 idle (started by the UDP sink above)
    endcase

    if (rx_rst) begin
        dl_w <= 0; dl_r <= 0; dl_r1 <= 6'd1; dl_qlast <= 0; dl_cnt <= 0; dl_lasts <= 0; dl_nz <= 0; dl_ge <= 0; dl_lnz <= 0; dec_w <= 0; dec_r <= 0;
        ix <= 0; hx <= 0; ix_z <= 1'b1;
        ex_ldc <= 0; ex_ldp <= 0; ex_ldl <= 0; ex_ldt <= 0;
        h_ip <= 0; h_l4ip <= 0; h_ge34 <= 0; h_iplen <= 0; h_l4end <= 0; h_frhi <= 0; h_frag <= 0; h_proto <= 0; h_w <= 0; h_pc <= 0; ix_47 <= 1'b0; ix_lt47 <= 1'b1; o_valid <= 0; j_state <= 0;
    end
end

// ============================================================================ CDC helpers
// RX -> TX mailbox (TCP feedback), refreshed continuously
// LE cut 2026-12-05 #5: the TCP sink needs {rcv_nxt, ack_req}, the TCP source {last_ack,
// ack_seen, window, dup}, so the 32- and 8-bit fields carry the one of the armed mode
// (cfg_mode is quasi-static); every sample is tagged with the RX arm epoch.
localparam MB_W = 4 + 32 + 8 + 16 + 8 + 8;               // 76
reg  [MB_W-1:0] mb_hold = 0;
reg             mb_req = 0;
reg  [1:0]      mb_ack_s = 0;
reg             mb_ack = 0;
reg  [1:0]      mb_req_s = 0;
reg  [MB_W-1:0] mb_cap = 0;
always @(posedge rx_clk) begin
    mb_ack_s <= {mb_ack_s[0], mb_ack};
    if (mb_ack_s[1] == mb_req) begin
        mb_hold <= {rx_epoch, (cfg_mode == M_TCP_SRC) ? rx_last_ack : rx_rcv_nxt,
                    (cfg_mode == M_TCP_SRC) ? rx_ack_seen : rx_ack_req, rx_last_wnd, rx_dup, rx_rst_cnt};
        mb_req <= ~mb_req;
    end
end
always @(posedge tx_clk) begin
    mb_req_s <= {mb_req_s[0], mb_req};
    if (mb_req_s[1] != mb_ack) begin mb_cap <= mb_hold; mb_ack <= mb_req_s[1]; end
end
wire [3:0]  tx_mb_epoch = mb_cap[75 -: 4];
wire [31:0] tx_rcv_nxt  = mb_cap[71 -: 32];             // TCP sink
wire [31:0] tx_peer_ack = mb_cap[71 -: 32];             // TCP source
wire [7:0]  tx_ack_req  = mb_cap[39 -: 8];              // TCP sink
wire [7:0]  tx_ack_seen = mb_cap[39 -: 8];              // TCP source
wire [15:0] tx_peer_wnd = mb_cap[31 -: 16];             // raw window
wire [7:0]  tx_dup      = mb_cap[15 -: 8];
wire [7:0]  tx_rst_cnt  = mb_cap[7 -: 8];

// RX statistics bank (layout at the port list); its view is read from core_clk
stat_bank #(.N(14), .CNT(16'h07FF), .CLRM(16'h003F), .A0(4'd5), .A1(4'd7)) rx_bank (
    .clk(rx_clk), .rst(rx_rst), .clr(en_rx && !en_rx_q), .ev(rx_ev),
    .amt0(e_plen), .amt1(rx_mac_amt), .amt2(16'd0),
    .dir({80'd0, {8'd0, rx_jit}, {8'd0, rx_udp_lost}, {8'd0, rx_rcv_nxt}, 440'd0}),
    .refresh(st_refresh), .raddr(st_rx_addr), .rdata(st_rx_word));

// ============================================================================ TX domain
reg [1:0] en_tx_s = 0, link_s = 0;
reg [2:0] stop_s = 0;
always @(posedge tx_clk) begin
    en_tx_s <= {en_tx_s[0], cfg_enable};
    link_s  <= {link_s[0], link_up};
    stop_s  <= {stop_s[1:0], stop_t};
end
wire en_tx    = en_tx_s[1];
wire stop_req = stop_s[2] ^ stop_s[1];
reg  en_tx_q = 0;

reg [6:0]  tx_pre = 0;
reg [9:0]  ms_pre = 0;
// microsecond age timers (LE cut 2026-12-05: a saturating up-counter instead of a 32-bit
// timestamp, subtractor and comparator each). 21 bits: every timeout must be < 2^21-1 us.
reg [20:0] ack_age = 0;                            // since the last ACK sent (TCP sink)
reg [20:0] prog_age = 0;                           // since the last forward progress (TCP source RTO)
reg [20:0] drain_age = 0;                          // since DRAIN was entered
reg [31:0] ms_left = 0;                            // duration bound: ms remaining
wire       us_tick = (tx_pre == CYC_PER_US - 7'd1);

reg [2:0]  t_state = S_IDLE;
reg [2:0]  t_reason = 0;
reg [31:0] snd_una = 0, snd_nxt = 0, snd_max = 0;
reg [20:0] rto_us = RTO_MIN21;
reg [7:0]  rto_cnt = 0;
reg [7:0]  dup_base = 0, ack_seen_done = 0, ack_req_done = 0;
reg [7:0]  rst_base = 0;
reg [3:0]  tx_epoch = 0;                           // arms seen by TX; mailbox valid when equal
reg [31:0] last_acked_rcv = 0;
reg [29:0] credit = 0;                             // < 2 * 1472 * 2^16 + rate < 2^29
reg [31:0] pcount = 0, sec_ctr = 0;
reg [19:0] usec_ctr = 0;                           // 0..999999
reg [15:0] ipid = 0;
reg [15:0] tx_ev = 0;                              // TX bank events (one-cycle pulses)
reg [15:0] tx_busy_amt = 0, tx_mac_amt = 0;
// payload bytes per counted frame: constant per mode (LE cut 2026-12-05 #5)
wire [15:0] tx_pay_amt = (cfg_mode == M_UDP_SRC) ? cfg_udp_len : cfg_mss;
reg [11:0] f_busy = 0;                             // cycles of the current fast frame so far
reg [10:0] mtx_len = 0;                            // MAC TX frame byte counter (frames < 2048 B)

// snd_una <= snd_nxt <= snd_max always holds (arm sets all three equal; a new segment moves
// snd_max up with snd_nxt; RTO and fast retransmit rewind snd_nxt to snd_una; an ACK moves
// snd_una and snd_nxt to at most snd_max), so "snd_nxt < snd_max" is a plain inequality
wire [29:0] len_q16  = {cfg_udp_len[13:0], 16'd0};             // udp_len <= 1472 < 2^11
wire [29:0] cap_q16  = {cfg_udp_len[12:0], 17'd0};             // burst limit: 2 datagrams

// ---- registered decision terms (timing closure 2026-12-05)
// Every term is registered from the state of the cycle before, so the arbiter and the TCP state
// updates see only flip-flops (the routed 2026-12-05 probe failed sys125 by 7 ns on the
// combinational snd_nxt + mss - snd_una <= window -> arbiter path). The terms are never used
// stale: w_hold blocks every decision for 4 cycles after any change of snd_una / snd_nxt /
// snd_max / rto_us / the ACK bookkeeping (arm, RTO, ACK feedback, frame start), and mb_age
// blocks the mailbox-derived ones until 3 cycles after a new mailbox sample. Decisions are only
// delayed by a few cycles (tens of ns), far below every TCP time scale.
// The peer window is taken from the mailbox itself (RX sets it to cfg_peer_wnd at arm and to
// the window of each new ACK): scaled, then limited to cfg_win_cap, one stage each.
reg  [2:0]  w_hold = 3'd4;
reg  [1:0]  mb_age = 2'd0;
reg  [31:0] snd_end_r = 0;                         // snd_nxt + mss: end of the next segment
reg  [31:0] infl_r = 0;                            // snd_end_r - snd_una: in flight after it
reg  [23:0] wnd_sc_r = 0, wnd_ef_r = 0;            // peer window scaled / min(scaled, win_cap)
reg         win_ok_r = 0, max_lt_end_r = 0, rexmit_r = 0, una_eq_max_r = 1, rto_r = 0;
reg         ack_take_r = 0, nxt_lt_ack_r = 0, dup3_r = 0, fb_pend_r = 0, ack_due_r = 0;
reg         mb_ep_ok_r = 0, credit_ok_r = 0, dur_done_r = 0, stop_pend = 0;
wire        mb_new = (mb_req_s[1] != mb_ack);      // mb_cap takes a new sample this cycle
reg         w_ok   = 1'b0;                     // w_hold == 0, registered (cleared with every set)
reg         mb3    = 1'b0;                     // mb_age == 3, registered
wire        mb_rdy = w_ok && mb3 && mb_ep_ok_r;

// TCP source events; a new data segment never starts in the same cycle, so a rewind of
// snd_nxt cannot be overwritten by the generator
wire rto_fire  = (cfg_mode == M_TCP_SRC) && w_ok && rto_r;
wire fb_new    = (cfg_mode == M_TCP_SRC) && mb_rdy && fb_pend_r;

// ---- scheduling conditions (evaluated at frame boundaries)
// Timing closure 2026-12-05 (2): the conditions are registered (want_*_r) and only qualified
// live by w_ok and, for data, by !rto_r / !fb_pend_r, which keeps a data segment, an RTO and an
// ACK feedback update out of the same cycle. A registered condition is one cycle older than the
// terms it is made of; every change of t_state, snd_*, the ACK bookkeeping or the mailbox epoch
// sets w_hold (4 cycles), which outlasts the term -> want_*_r chain (at most 4 stages).
reg  want_ack_r = 0, want_data_r = 0, want_udp_r = 0, rst_seen_r = 0, drain_to_r = 0;
// cfg_mode is quasi-static, so at most one of want_ack / want_data / want_udp can ever be true:
// the frame contents are selected by the (registered) mode, the want_* only enable the start
reg  md_sink = 0, md_src = 0;
reg  ms_z_hi = 1'b1, ms_z_lo = 1'b1, max_ms_set = 0;  // ms_left == 0 in two halves, registered
wire want_ack  = want_ack_r && w_ok;
wire want_data = want_data_r && w_ok && !rto_r && !fb_pend_r;
wire want_udp  = want_udp_r && w_ok;

// ---- arbiter + generator
localparam [1:0] A_IDLE = 2'd0, A_SLOW = 2'd1, A_FAST = 2'd2;
reg [1:0]  arb = A_IDLE;
reg [1:0]  f_kind = 0;                             // 0 TCP ACK, 1 TCP data, 2 UDP
reg [10:0] f_ix = 0;                               // next byte to load into the output register
reg        f_hdr = 1'b1;                           // f_ix[10:6] == 0, registered (timing 2026-12-06)
reg [10:0] f_last = 0;                             // index of the last byte (no FCS/padding)
reg        f_all = 0;                              // the last byte has been loaded
// output register towards the MAC (timing closure 2026-12-05: the byte multiplexer ends in a
// flip-flop instead of running on into the MAC's CRC logic)
reg [7:0]  o_d = 0;
reg        o_v = 0, o_l = 0;
// LE cut 2026-12-05 #4: f_seq / f_ack hold the TCP sequence / acknowledgement numbers, or the
// iperf3 usec / sec of a UDP datagram; its pcount is pcount itself and the IP identification
// is ipid itself (both only change at a frame boundary); the window field is one of two values
reg [31:0] f_seq = 0, f_ack = 0;
reg        f_wnd_half = 0;
wire [15:0] f_wnd = f_wnd_half ? 16'h8000 : 16'hFFFF;
wire [15:0] f_id  = ipid;
reg         f_udp = 1'b0;                          // f_kind == 2 (registered with it, timing 2026-12-06)
// LE cut #5: the lengths follow from f_last alone. IP total length = f_last - 13; f_len2 is the
// UDP length (UDP: f_last - 33) or the TCP payload length (TCP: f_last - 53). Timing closure
// (2): both are registered every cycle; f_last / f_kind are set at the frame start, and the
// first use (checksum step 4) is 5 cycles later.
reg  [10:0] f_iplen11 = 0, f_len2 = 0;
wire [15:0] f_iplen = {5'd0, f_iplen11};
wire [15:0] f_plen  = {5'd0, f_len2};
wire [15:0] f_ulen  = {5'd0, f_len2};
reg [16:0] f_ipsum = 0, f_l4sum = 0;              // deferred end-around carry in bit 16
wire [15:0] f_ipcs = ~f_ipsum[15:0], f_l4cs = ~f_l4sum[15:0];
reg [3:0]  f_step = 0;

// Checksums are summed one 16-bit word per cycle (LE cut 2026-12-05: two accumulators instead
// of a 9- and a 15-operand adder tree). The constant words are the start values set when the
// frame is chosen: IP 0x4500 + 0x4000 + (TTL 64 << 8 | proto), TCP 6 + 20 + 0x5010.
// One word multiplexer serves both sums: steps 0..3 are the address words (both sums), 4..11
// the TCP/UDP words (L4 only), 12..13 the IP total length and identification (IP only), 14..15
// zero. Each add also adds back the previous carry (bit 16); the zero steps add only that
// carry, which leaves bit 16 clear and the low half folded (step 15 repeats until the frame
// ends). Timing closure (2): the word is registered (f_wd_r) and added one cycle later. The IP
// sum is final by cycle 18 of the frame, the L4 sum earlier; their bytes are fetched from byte
// 22 (IP) and 48 (L4) on, i.e. not before cycle 23.
reg [15:0] f_word;
always @* begin
    case (f_step)
        4'd0:  f_word = cfg_local_ip[31:16];
        4'd1:  f_word = cfg_local_ip[15:0];
        4'd2:  f_word = cfg_peer_ip[31:16];
        4'd3:  f_word = cfg_peer_ip[15:0];
        4'd4:  f_word = f_plen;
        4'd5:  f_word = cfg_local_port;
        4'd6:  f_word = cfg_peer_port;
        4'd7:  f_word = f_seq[31:16];
        4'd8:  f_word = f_seq[15:0];
        4'd9:  f_word = f_ack[31:16];
        4'd10: f_word = f_ack[15:0];
        4'd11: f_word = f_wnd;
        4'd12: f_word = f_iplen;
        4'd13: f_word = f_id;
        default: f_word = 16'h0000;
    endcase
end
wire        f_ipadd  = (f_step <= 4'd3) || (f_step >= 4'd12);
wire        f_l4add  = (f_step <= 4'd11) || (f_step >= 4'd14);
reg  [15:0] f_wd_r = 0;
reg         f_ipadd_r = 0, f_l4add_r = 0;

assign s_slow_tready = (arb == A_SLOW) && m_tx_tready;

// Frame bytes (timing closure 2): the header is fetched as 16-bit halfwords. f_hw holds the
// halfword of byte f_ix; f_hwn is registered every cycle with the halfword AFTER the one of
// f_ix, and f_hw takes it when the odd byte of a halfword is loaded. f_ix is 0 whenever the
// generator is idle, so the first halfword is f_hw = hw 0 (set at the frame start) and f_hwn
// = hw 1. Every source is stable from the frame start, except the checksums (see above).
reg  [15:0] f_hw = 0, f_hwn = 0;
reg  [15:0] hw_next;
always @* begin
    hw_next = 16'h0000;
    if (f_hdr) case (f_ix[5:1])                     // halfword index + 1
        5'd0:  hw_next = cfg_peer_mac[31:16];
        5'd1:  hw_next = cfg_peer_mac[15:0];
        5'd2:  hw_next = cfg_local_mac[47:32];
        5'd3:  hw_next = cfg_local_mac[31:16];
        5'd4:  hw_next = cfg_local_mac[15:0];
        5'd5:  hw_next = 16'h0800;
        5'd6:  hw_next = 16'h4500;
        5'd7:  hw_next = f_iplen;
        5'd8:  hw_next = f_id;
        5'd9:  hw_next = 16'h4000;                                  // DF
        5'd10: hw_next = {8'd64, f_udp ? 8'd17 : 8'd6};
        5'd11: hw_next = f_ipcs;
        5'd12: hw_next = cfg_local_ip[31:16];
        5'd13: hw_next = cfg_local_ip[15:0];
        5'd14: hw_next = cfg_peer_ip[31:16];
        5'd15: hw_next = cfg_peer_ip[15:0];
        5'd16: hw_next = cfg_local_port;
        5'd17: hw_next = cfg_peer_port;
        // UDP: length, checksum 0, iperf3 sec (f_ack), usec (f_seq), pcount (32 or 64 bit)
        // TCP: seq, ack, doff 5 + ACK, window, checksum, urgent pointer 0, zero payload
        5'd18: hw_next = f_udp ? f_ulen : f_seq[31:16];
        5'd19: hw_next = f_udp ? 16'h0000 : f_seq[15:0];
        5'd20: hw_next = f_ack[31:16];
        5'd21: hw_next = f_ack[15:0];
        5'd22: hw_next = f_udp ? f_seq[31:16] : 16'h5010;
        5'd23: hw_next = f_udp ? f_seq[15:0] : f_wnd;
        5'd24: hw_next = !f_udp ? f_l4cs : cfg_pcount64 ? 16'h0000 : pcount[31:16];
        5'd25: hw_next = (f_udp && !cfg_pcount64) ? pcount[15:0] : 16'h0000;
        5'd26: hw_next = (f_udp && cfg_pcount64) ? pcount[31:16] : 16'h0000;
        5'd27: hw_next = (f_udp && cfg_pcount64) ? pcount[15:0] : 16'h0000;
        default: hw_next = 16'h0000;
    endcase
end
wire [7:0] f_byte = f_ix[0] ? f_hw[7:0] : f_hw[15:8];

assign m_tx_tdata  = (arb == A_SLOW) ? s_slow_tdata  : o_d;
assign m_tx_tvalid = (arb == A_SLOW) ? s_slow_tvalid : o_v;
assign m_tx_tlast  = (arb == A_SLOW) ? s_slow_tlast  : o_l;
assign m_tx_tuser  = (arb == A_SLOW) ? s_slow_tuser  : 1'b0;

always @(posedge tx_clk) begin
    en_tx_q <= en_tx;
    tx_ev <= 16'd0;

    // ---- registered decision terms (see above)
    snd_end_r    <= snd_nxt + {16'd0, cfg_mss};
    infl_r       <= snd_end_r - snd_una;
    wnd_sc_r     <= scale_wnd(tx_peer_wnd, cfg_peer_ws);
    wnd_ef_r     <= (wnd_sc_r < cfg_win_cap) ? wnd_sc_r : cfg_win_cap;
    win_ok_r     <= (infl_r <= {8'd0, wnd_ef_r});
    max_lt_end_r <= seq_lt(snd_max, snd_end_r);
    rexmit_r     <= (snd_nxt != snd_max);
    una_eq_max_r <= (snd_una == snd_max);
    rto_r        <= (snd_una != snd_max) && (prog_age > rto_us);
    ack_take_r   <= seq_lt(snd_una, tx_peer_ack) && !seq_lt(snd_max, tx_peer_ack);
    nxt_lt_ack_r <= seq_lt(snd_nxt, tx_peer_ack);
    dup3_r       <= ((tx_dup - dup_base) >= 8'd3);
    fb_pend_r    <= (tx_ack_seen != ack_seen_done);
    ack_due_r    <= (tx_ack_req != ack_req_done) ||
                    (ack_age >= ACK_DELAY21 && tx_rcv_nxt != last_acked_rcv);
    mb_ep_ok_r   <= (tx_mb_epoch == tx_epoch);
    credit_ok_r  <= (cfg_rate_q16 == 0) || (credit >= len_q16);
    ms_z_hi      <= (ms_left[31:16] == 16'd0);
    ms_z_lo      <= (ms_left[15:0] == 16'd0);
    max_ms_set   <= (cfg_max_ms != 32'd0);
    dur_done_r   <= max_ms_set && ms_z_hi && ms_z_lo;
    md_sink      <= (cfg_mode == M_TCP_SINK);
    md_src       <= (cfg_mode == M_TCP_SRC);
    want_ack_r   <= (cfg_mode == M_TCP_SINK) && mb3 && mb_ep_ok_r &&
                    (t_state == S_RUN || t_state == S_DRAIN) && ack_due_r;
    want_data_r  <= (cfg_mode == M_TCP_SRC) && mb3 && mb_ep_ok_r && !rto_r && !fb_pend_r &&
                    ((t_state == S_RUN) || (t_state == S_DRAIN && rexmit_r)) && win_ok_r;
    want_udp_r   <= (cfg_mode == M_UDP_SRC) && (t_state == S_RUN) && credit_ok_r;
    mb_age       <= mb_new ? 2'd0 : (mb_age == 2'd3) ? 2'd3 : mb_age + 2'd1;
    // generator pipeline (timing closure 2)
    f_iplen11    <= f_last - 11'd13;
    f_len2       <= f_last - (f_udp ? 11'd33 : 11'd53);
    f_hwn        <= hw_next;
    f_ipadd_r    <= 1'b0; f_l4add_r <= 1'b0;           // set in A_FAST below
    if (w_hold != 3'd0) w_hold <= w_hold - 3'd1;
    w_ok         <= (w_hold <= 3'd1);              // cleared below wherever w_hold is set
    mb3          <= !mb_new && (mb_age >= 2'd2);
    rst_seen_r   <= (tx_rst_cnt != rst_base);          // used with w_ok: rst_base is set at arm
    drain_to_r   <= (drain_age > DRAIN_MAX21);         // used with w_ok: drain_age is cleared with w_hold
    if (stop_req) stop_pend <= 1'b1;

    // ---- MAC TX counters (MON-05), all frames; the MAC pads to 60 B + FCS
    if (m_tx_tvalid && m_tx_tready) begin
        mtx_len <= m_tx_tlast ? 11'd0 : mtx_len + 11'd1;
        if (m_tx_tlast) begin
            tx_ev[6] <= 1'b1; tx_ev[7] <= 1'b1;
            tx_mac_amt <= (mtx_len < 11'd59) ? 16'd64 : {5'd0, mtx_len} + 16'd5;
        end
    end

    // ---- time base
    if (us_tick) begin
        tx_pre <= 0;
        if (~&ack_age)   ack_age   <= ack_age   + 21'd1;   // saturating; cleared below
        if (~&prog_age)  prog_age  <= prog_age  + 21'd1;
        if (~&drain_age) drain_age <= drain_age + 21'd1;
        if (usec_ctr == 20'd999999) begin usec_ctr <= 0; sec_ctr <= sec_ctr + 32'd1; end
        else usec_ctr <= usec_ctr + 20'd1;
        if (ms_pre == 10'd999) begin ms_pre <= 0; if (!(ms_z_hi && ms_z_lo)) ms_left <= ms_left - 32'd1; end
        else ms_pre <= ms_pre + 10'd1;
    end else tx_pre <= tx_pre + 7'd1;

    // ---- UDP token bucket
    if (cfg_rate_q16 != 0 && t_state == S_RUN && credit < cap_q16)
        credit <= credit + {13'd0, cfg_rate_q16};

    // ---- arm / disarm
    if (en_tx && !en_tx_q) begin
        t_state <= S_RUN; t_reason <= 0; tx_epoch <= tx_epoch + 4'd1; rst_base <= tx_rst_cnt;
        snd_una <= cfg_snd_nxt; snd_nxt <= cfg_snd_nxt; snd_max <= cfg_snd_nxt;
        rto_us <= RTO_MIN21; prog_age <= 0; rto_cnt <= 0;
        dup_base <= tx_dup; ack_seen_done <= tx_ack_seen; ack_req_done <= tx_ack_req;
        ack_age <= 0; last_acked_rcv <= cfg_rcv_nxt;
        credit <= 0; pcount <= 0; usec_ctr <= 0; sec_ctr <= cfg_udp_sec0; ms_left <= cfg_max_ms; ms_pre <= 0;
        w_hold <= 3'd4; w_ok <= 1'b0; stop_pend <= 1'b0;
        // TX bank words 0-5 are zeroed by the bank itself (clr = en_tx && !en_tx_q)
    end else if (!en_tx) begin
        if (t_state == S_RUN || t_state == S_DRAIN) t_reason <= R_DISABLED;
        t_state <= S_IDLE; w_hold <= 3'd4; w_ok <= 1'b0;                  // (every t_state change sets w_hold)
    end else if (t_state == S_RUN || t_state == S_DRAIN) begin
        // ---- stop conditions (a host stop is kept in stop_pend until it can be decided)
        if (!link_s[1])                  begin t_state <= S_STOPPED; t_reason <= R_LINK; w_hold <= 3'd4; w_ok <= 1'b0; end
        else if (rst_seen_r && w_ok)     begin t_state <= S_STOPPED; t_reason <= R_RST;  w_hold <= 3'd4; w_ok <= 1'b0; end
        else if (t_state == S_RUN && w_ok && (stop_pend || dur_done_r)) begin
            t_reason <= stop_pend ? R_HOST : R_DURATION; stop_pend <= 1'b0; w_hold <= 3'd4; w_ok <= 1'b0;
            if (cfg_mode == M_TCP_SRC && !una_eq_max_r) begin t_state <= S_DRAIN; drain_age <= 0; end
            else t_state <= S_STOPPED;
        end else if (t_state == S_DRAIN && w_ok &&
                     (una_eq_max_r || drain_to_r)) begin
            t_state <= S_STOPPED; w_hold <= 3'd4; w_ok <= 1'b0;
        end

        // ---- TCP source: retransmission timer
        if (cfg_mode == M_TCP_SRC) begin
            if (una_eq_max_r) prog_age <= 0;
            else if (rto_fire) begin
                snd_nxt <= snd_una; prog_age <= 0; w_hold <= 3'd4; w_ok <= 1'b0;
                rto_us <= (rto_us >= (RTO_MAX21 >> 1)) ? RTO_MAX21 : (rto_us << 1);
                rto_cnt <= rto_cnt + 8'd1; tx_ev[3] <= 1'b1;               // RTO event
                if (rto_cnt + 8'd1 >= RTO_MAX_CNT) begin t_state <= S_STOPPED; t_reason <= R_RTO; end   // w_hold set above
            end
            // ---- ACK feedback from the RX side (newest sample; coalesced counts stay exact)
            if (fb_new) begin
                ack_seen_done <= tx_ack_seen; w_hold <= 3'd4; w_ok <= 1'b0;
                if (ack_take_r) begin
                    snd_una <= tx_peer_ack; prog_age <= 0; rto_us <= RTO_MIN21; rto_cnt <= 0;
                    dup_base <= tx_dup;
                    if (nxt_lt_ack_r) snd_nxt <= tx_peer_ack;
                end else if (dup3_r && !una_eq_max_r) begin
                    snd_nxt <= snd_una; dup_base <= tx_dup; tx_ev[2] <= 1'b1;   // fast retransmit: go-back-N
                end
            end
        end
    end

    // ---- arbiter / generator
    case (arb)
    A_IDLE: begin
        f_ix <= 0; f_hdr <= 1'b1; f_all <= 0;
        f_hw <= cfg_peer_mac[47:32];                                // halfword 0
        if (s_slow_tvalid) begin
            arb <= A_SLOW;                                       // control plane first (TEST-07)
        end else if (want_ack || want_data || want_udp) begin
            arb <= A_FAST; f_step <= 4'd0; w_hold <= 3'd4; w_ok <= 1'b0;
            // constant words of the two sums (see f_word)
            f_ipsum <= (md_sink || md_src) ? 17'h0C506 : 17'h0C511;         // TCP : UDP
            f_l4sum <= 17'h0502A;
            tx_ev[0] <= 1'b1; f_busy <= 12'd0;                              // frame counted
            if (md_sink) begin                                              // want_ack
                f_kind <= 2'd0; f_udp <= 1'b0; f_seq <= snd_nxt; f_ack <= tx_rcv_nxt;
                f_wnd_half <= cfg_our_ws;                       // 0x8000: 4 MiB with scale 7
                ack_req_done <= tx_ack_req; last_acked_rcv <= tx_rcv_nxt; ack_age <= 0;
                f_last <= 11'd53;
            end else if (md_src) begin                                      // want_data
                // the acknowledgement number of our data segments is the slot's RCV.NXT, which
                // stays constant while armed (LE cut #5: no copy)
                f_kind <= 2'd1; f_udp <= 1'b0; f_seq <= snd_nxt; f_ack <= cfg_rcv_nxt;
                f_wnd_half <= 1'b0;
                f_last <= 11'd53 + cfg_mss[10:0];
                snd_nxt <= snd_end_r;
                if (rexmit_r) tx_ev[1] <= 1'b1;                             // retransmitted segment
                if (max_lt_end_r) begin
                    snd_max <= snd_end_r; tx_ev[5] <= 1'b1;                 // unique payload
                end
            end else begin                                                  // want_udp
                f_kind <= 2'd2; f_udp <= 1'b1; f_ack <= sec_ctr; f_seq <= {12'd0, usec_ctr};
                pcount <= pcount + 32'd1;
                f_last <= 11'd41 + cfg_udp_len[10:0];
                if (cfg_rate_q16 != 0) credit <= credit - len_q16;
                tx_ev[5] <= 1'b1;                                           // datagram payload
            end
        end
    end
    A_SLOW: if (s_slow_tvalid && m_tx_tready && s_slow_tlast) arb <= A_IDLE;
    A_FAST: begin
        if (~&f_busy) f_busy <= f_busy + 12'd1;
        // checksums, one word per cycle (TCP pseudo header + header with checksum 0; the
        // payload is all zeros); the word is registered, the add follows one cycle later
        f_wd_r <= f_word; f_ipadd_r <= f_ipadd; f_l4add_r <= f_l4add;
        if (f_ipadd_r) f_ipsum <= {1'b0, f_ipsum[15:0]} + {1'b0, f_wd_r} + {16'd0, f_ipsum[16]};
        if (f_l4add_r) f_l4sum <= {1'b0, f_l4sum[15:0]} + {1'b0, f_wd_r} + {16'd0, f_l4sum[16]};
        if (f_step != 4'd15) f_step <= f_step + 4'd1;
        // output register: load the next byte when it is empty or being taken this cycle
        if (!f_all && (!o_v || m_tx_tready)) begin
            o_d <= f_byte; o_l <= (f_ix == f_last); o_v <= 1'b1;
            if (f_ix[0]) f_hw <= f_hwn;                                 // next halfword
            if (f_ix == f_last) f_all <= 1'b1;
            else begin f_ix <= f_ix + 11'd1; f_hdr <= f_hdr && (f_ix[5:0] != 6'h3F); end
        end else if (o_v && m_tx_tready) begin
            o_v <= 1'b0;
            if (f_all) begin                                                // last byte taken
                arb <= A_IDLE; ipid <= ipid + 16'd1; f_ix <= 11'd0; f_hdr <= 1'b1;
                tx_ev[4] <= 1'b1; tx_busy_amt <= {4'd0, f_busy} + 16'd1;   // busy cycles of this frame
            end
        end
    end
    default: arb <= A_IDLE;
    endcase

    if (tx_rst) begin
        arb <= A_IDLE; t_state <= S_IDLE; o_v <= 1'b0; f_all <= 1'b0; f_ix <= 11'd0; f_hdr <= 1'b1; w_hold <= 3'd4; w_ok <= 1'b0;
    end
end

// TX statistics bank (layout at the port list); its view is read from core_clk
stat_bank #(.N(11), .CNT(16'h00FF), .CLRM(16'h003F), .A0(4'd4), .A1(4'd5), .A2(4'd7)) tx_bank (
    .clk(tx_clk), .rst(tx_rst), .clr(en_tx && !en_tx_q), .ev(tx_ev),
    .amt0(tx_busy_amt), .amt1(tx_pay_amt), .amt2(tx_mac_amt),
    .dir({200'd0, {8'd0, snd_max}, {8'd0, snd_una}, {13'd0, t_state, 5'd0, t_reason, 16'd0}, 320'd0}),
    .refresh(st_refresh), .raddr(st_tx_addr), .rdata(st_tx_word));

// "stopped" for the GD32 event line: one level, synchronised to core_clk
reg       stopped_tx = 0;
reg [1:0] stopped_c = 0;
always @(posedge tx_clk)   stopped_tx <= (t_state == S_STOPPED);
always @(posedge core_clk) stopped_c  <= {stopped_c[0], stopped_tx};
assign st_stopped = stopped_c[1];

endmodule
