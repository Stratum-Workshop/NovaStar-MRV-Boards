// MRV308_Rebuild ICMP echo responder + board-initiated ping (TEST-01). Verilog-2001.
//
// STATUS: written offline 2026-12-03. 2026-12-04: tb_icmp_engine PASS in Icarus Verilog 13.0; synthesizes in HqFPGA 3.0.5 (-infer_rom off). Not yet on hardware. Testbench: tb/tb_icmp_engine.v.
//
// Connects to an IPv4 payload port of verilog-ethernet ip_complete/udp_complete
// (the non-UDP "m_ip_*" output after a protocol demux, and an "s_ip_*" input
// through an IP TX arbiter shared with the TCP engine).
//
// Echo responder
//   * verifies the ICMP checksum (RFC 792 / RFC 1071) and drops bad messages
//   * reply checksum by incremental update (RFC 1624): type 8 -> 0
//   * data up to MAX_DATA bytes buffered in one EBR; larger requests dropped
//   * one reply in flight; a request arriving while busy is dropped & counted
// Ping client
//   * zero-filled payload, so the request checksum needs no payload pass
//   * send timestamps (1 us) per seq mod 32; replies matched by id/seq/source
//   * duplicate and late replies are counted, never reported as RTT samples
//   * results (seq, rtt_us) go to a 32-entry ring drained by the GD32
module icmp_engine #(
    parameter MAX_DATA = 1024           // bytes after the 8-byte ICMP header
)(
    input  wire        clk,
    input  wire        rst,
    input  wire [31:0] local_ip,
    input  wire [47:0] now_us,          // free-running monotonic us counter
    input  wire        ms_tick,         // 1 ms strobe in clk domain
    // IP RX (all non-UDP IP traffic may be presented; non-ICMP is drained)
    input  wire        s_hdr_valid,
    output wire        s_hdr_ready,
    input  wire [3:0]  s_ihl,
    input  wire [15:0] s_length,        // IP total length
    input  wire [7:0]  s_protocol,
    input  wire [31:0] s_source_ip,
    input  wire [31:0] s_dest_ip,
    input  wire [7:0]  s_tdata,
    input  wire        s_tvalid, s_tlast, s_tuser,
    output wire        s_tready,
    // IP TX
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
    // ping control (from register file)
    input  wire [31:0] ping_target,
    input  wire [15:0] ping_id,
    input  wire [10:0] ping_size,       // data bytes, 0..MAX_DATA
    input  wire [9:0]  ping_count,      // 1..1000
    input  wire [15:0] ping_interval_ms,// >= 10
    input  wire [31:0] ping_timeout_us, // <= 5 000 000
    input  wire        ping_go,         // 1-cycle pulse
    input  wire        ping_stop,       // 1-cycle pulse
    output reg         ping_busy = 0,
    output reg  [9:0]  ping_sent = 0,
    output reg  [9:0]  ping_received = 0,
    output reg  [9:0]  ping_late = 0,
    output reg  [9:0]  ping_dup = 0,
    // result ring
    input  wire        res_pop,         // 1-cycle pulse, pops the head entry
    output wire [5:0]  res_count,
    output wire [15:0] res_seq,
    output wire [31:0] res_rtt_us,
    output reg  [9:0]  res_overflow = 0,
    // counters
    output reg  [23:0] echo_rx = 0,
    output reg  [23:0] echo_tx = 0,
    output reg  [23:0] drop_busy = 0,
    output reg  [23:0] drop_oversize = 0,
    output reg  [23:0] drop_badsum = 0
);

// ------------------------------------------------------------------ helpers
function [15:0] fold;               // ones-complement fold of a 32-bit sum
    input [31:0] s;
    reg [31:0] t;
    begin
        t = {16'd0, s[15:0]} + {16'd0, s[31:16]};
        t = {16'd0, t[15:0]} + {16'd0, t[31:16]};
        fold = t[15:0];
    end
endfunction

// ------------------------------------------------------------------ reply buffer
reg [7:0] data_mem [0:MAX_DATA-1];
reg [9:0] mem_raddr = 0;
reg [7:0] mem_q = 0;
always @(posedge clk) mem_q <= data_mem[mem_raddr];

// ------------------------------------------------------------------ RX
reg        rx_active = 0;
reg        rx_icmp = 0;            // ICMP addressed to us
reg        rx_store = 0;           // echo request data goes to the buffer
reg [15:0] rx_idx = 0;
reg [15:0] rx_icmp_len = 0;
reg [31:0] rx_src = 0;
reg [7:0]  rx_type = 0, rx_code = 0, rx_hi = 0;
reg [15:0] rx_csum = 0, rx_id = 0, rx_seq = 0;
reg [31:0] rx_sum = 0;             // sum of all words except the checksum field
reg        rx_err = 0;

// reply descriptor
reg        reply_pending = 0;
reg [31:0] reply_dst = 0;
reg [15:0] reply_id = 0, reply_seq = 0, reply_csum = 0;
reg [10:0] reply_dlen = 0;

assign s_hdr_ready = !rx_active;
assign s_tready    = rx_active;

wire [7:0]  rx_byte  = s_tdata;
wire [15:0] rx_word  = {rx_hi, rx_byte};
// Evaluated while the LAST byte is on the bus (its own add has not happened yet):
// odd index  -> the word {rx_hi, byte} completes now (excluded if it is the checksum word)
// even index -> odd-length message, trailing byte padded with zero (RFC 1071)
wire [31:0] sum_final = rx_idx[0] ? rx_sum + ((rx_idx == 16'd3) ? 32'd0 : {16'd0, rx_word})
                                  : rx_sum + {16'd0, rx_byte, 8'h00};
wire [15:0] csum_word_final = (rx_idx == 16'd3) ? rx_word : rx_csum;

// ------------------------------------------------------------------ ping state
reg [15:0] ping_seq_next = 0;
reg [15:0] ping_ms_left = 0;
reg [31:0] last_send_us = 0;
reg        req_pending = 0;
reg [15:0] req_seq = 0;
reg [31:0] send_ts [0:31];
reg [31:0] replied = 0;            // bit per seq mod 32

reg [47:0] ring [0:31];            // {seq, rtt}
reg [4:0]  ring_wr = 0, ring_rd = 0;
reg [5:0]  ring_n = 0;
assign res_count  = ring_n;
assign res_seq    = ring[ring_rd][47:32];
assign res_rtt_us = ring[ring_rd][31:0];

// ------------------------------------------------------------------ TX
reg [2:0]  tx_state = 0;           // 0 idle, 1 hdr, 2 bytes, 3 RAM wait
reg        tx_is_reply = 0;
reg [10:0] tx_idx = 0;
reg [10:0] tx_dlen = 0;
reg [15:0] tx_id = 0, tx_seq = 0, tx_csum = 0;
reg [31:0] tx_dst = 0;

wire [15:0] req_csum = ~fold(32'h0800 + {16'd0, ping_id} + {16'd0, req_seq});

assign m_hdr_valid = (tx_state == 3'd1);
assign m_length    = 16'd28 + {5'd0, tx_dlen};
assign m_protocol  = 8'd1;
assign m_ttl       = 8'd64;
assign m_source_ip = local_ip;
assign m_dest_ip   = tx_dst;
assign m_tuser     = 1'b0;
assign m_tvalid    = (tx_state == 3'd2);
assign m_tlast     = (tx_idx == 16'd7 + {5'd0, tx_dlen});

reg [7:0] tx_byte;
always @* begin
    case (tx_idx)
        11'd0: tx_byte = tx_is_reply ? 8'd0 : 8'd8;
        11'd1: tx_byte = 8'd0;
        11'd2: tx_byte = tx_csum[15:8];
        11'd3: tx_byte = tx_csum[7:0];
        11'd4: tx_byte = tx_id[15:8];
        11'd5: tx_byte = tx_id[7:0];
        11'd6: tx_byte = tx_seq[15:8];
        11'd7: tx_byte = tx_seq[7:0];
        default: tx_byte = tx_is_reply ? mem_q : 8'd0;
    endcase
end
assign m_tdata = tx_byte;

// With no ICMP data the LAST byte is the sequence low byte (index 7), which the payload
// case statement is only now latching: use the byte on the bus for every end-of-message
// decision, else a zero-data echo would be answered (and matched) with a stale sequence.
wire [15:0] rx_seq_eff = (rx_idx == 16'd7) ? {rx_seq[15:8], rx_byte} : rx_seq;
wire [4:0]  match_slot = rx_seq_eff[4:0];
wire [15:0] seq_age    = ping_seq_next - rx_seq_eff;      // 1..32 if outstanding
wire [31:0] rtt_now    = now_us[31:0] - send_ts[match_slot];

// end-of-message decisions, shared by the counters and the ring occupancy
wire rx_end      = s_tvalid && s_tready && s_tlast && rx_icmp;
wire rx_ok       = !rx_err && !s_tuser && (rx_idx + 16'd1 == rx_icmp_len) &&
                   (fold(sum_final + {16'd0, csum_word_final}) == 16'hFFFF);
wire reply_match = (rx_type == 8'd0) && (rx_code == 8'd0) && (ping_sent != 0) &&
                   (rx_src == ping_target) && (rx_id == ping_id) &&
                   (seq_age != 0) && (seq_age <= 16'd32);
wire ring_push   = rx_end && rx_ok && reply_match && !replied[match_slot] &&
                   (rtt_now <= ping_timeout_us) && (ring_n != 6'd32);
wire ring_pop    = res_pop && (ring_n != 0);

// replied[] is updated as a whole vector from set/clear masks: a dynamic single-bit write
// makes HqFPGA infer a RAM with an asynchronous read port, which it cannot build
// (MG-RAM-011). Priority as in the clocked block: ping_go clears all, a request sent
// clears its bit, a first reply sets its bit.
wire        replied_set = rx_end && rx_ok && !(rx_type == 8'd8 && rx_code == 8'd0) &&
                          reply_match && !replied[match_slot];
wire        replied_clr = (tx_state == 3'd1) && m_hdr_ready && !tx_is_reply;
wire [31:0] replied_nxt = ((replied | (replied_set ? (32'd1 << match_slot) : 32'd0)) &
                           ~(replied_clr ? (32'd1 << tx_seq[4:0]) : 32'd0));

always @(posedge clk) begin
    if (rst) begin
        rx_active <= 0; reply_pending <= 0; req_pending <= 0; tx_state <= 0;
        ping_busy <= 0; ping_sent <= 0; ping_received <= 0; ping_late <= 0; ping_dup <= 0;
        ring_wr <= 0; ring_rd <= 0; ring_n <= 0; res_overflow <= 0; replied <= 0;
        echo_rx <= 0; echo_tx <= 0; drop_busy <= 0; drop_oversize <= 0; drop_badsum <= 0;
    end else begin
        replied <= replied_nxt;                 // ping_go below overrides
        // ---------------------------------------------------------- RX header
        if (s_hdr_valid && s_hdr_ready) begin
            rx_active <= 1; rx_idx <= 0; rx_sum <= 0; rx_err <= 0; rx_src <= s_source_ip;
            rx_icmp <= (s_protocol == 8'd1) && (s_ihl == 4'd5) && (local_ip != 0) &&
                       (s_dest_ip == local_ip) && (s_length >= 16'd28);
            rx_icmp_len <= s_length - 16'd20;
            // the buffer can be filled only if no reply is waiting or being sent
            rx_store <= !reply_pending && !(tx_state != 0 && tx_is_reply) &&
                        (s_length - 16'd28 <= MAX_DATA);
        end
        // ---------------------------------------------------------- RX payload
        if (s_tvalid && s_tready) begin
            rx_idx <= rx_idx + 16'd1;
            if (s_tuser) rx_err <= 1;
            if (rx_icmp) begin
                case (rx_idx)
                    16'd0: rx_type <= rx_byte;
                    16'd1: rx_code <= rx_byte;
                    16'd4: rx_id[15:8]  <= rx_byte;  16'd5: rx_id[7:0]  <= rx_byte;
                    16'd6: rx_seq[15:8] <= rx_byte;  16'd7: rx_seq[7:0] <= rx_byte;
                    default: ;
                endcase
                if (!rx_idx[0]) rx_hi <= rx_byte;
                else if (rx_idx == 16'd3) rx_csum <= rx_word;
                else rx_sum <= rx_sum + {16'd0, rx_word};
                if (rx_store && rx_idx >= 16'd8 && rx_idx < 16'd8 + MAX_DATA)
                    data_mem[rx_idx - 16'd8] <= rx_byte;
            end
            if (s_tlast) begin
                rx_active <= 0;
                if (rx_icmp) begin
                    if (!rx_ok) begin
                        drop_badsum <= drop_badsum + 24'd1;               // truncated, errored or bad checksum
                    end else if (rx_type == 8'd8 && rx_code == 8'd0) begin
                        echo_rx <= echo_rx + 24'd1;
                        if (rx_icmp_len - 16'd8 > MAX_DATA) drop_oversize <= drop_oversize + 24'd1;
                        else if (!rx_store) drop_busy <= drop_busy + 24'd1;
                        else begin
                            reply_pending <= 1; reply_dst <= rx_src;
                            reply_id <= rx_id; reply_seq <= rx_seq_eff;
                            reply_dlen <= rx_icmp_len[10:0] - 11'd8;
                            reply_csum <= ~fold(sum_final + 32'h0000F7FF);   // RFC 1624: -0x0800
                        end
                    end else if (reply_match) begin
                        if (replied[match_slot]) ping_dup <= ping_dup + 10'd1;
                        else begin
                            if (rtt_now > ping_timeout_us) ping_late <= ping_late + 10'd1;
                            else begin
                                ping_received <= ping_received + 10'd1;
                                if (ring_n == 6'd32) res_overflow <= res_overflow + 10'd1;
                            end
                        end
                    end
                end
            end
        end

        // ---------------------------------------------------------- result ring
        if (ring_push) begin
            ring[ring_wr] <= {rx_seq_eff, rtt_now};
            ring_wr <= ring_wr + 5'd1;
        end
        if (ring_pop) ring_rd <= ring_rd + 5'd1;
        ring_n <= ring_n + (ring_push ? 6'd1 : 6'd0) - (ring_pop ? 6'd1 : 6'd0);

        // ---------------------------------------------------------- ping scheduler
        if (ping_go) begin
            ping_busy <= 1; ping_sent <= 0; ping_received <= 0; ping_late <= 0; ping_dup <= 0;
            ping_seq_next <= 0; ping_ms_left <= 0; replied <= 0;
        end else if (ping_stop) begin
            ping_busy <= 0; req_pending <= 0;
        end else if (ping_busy) begin
            if (ms_tick && ping_ms_left != 0) ping_ms_left <= ping_ms_left - 16'd1;
            if (ping_sent != ping_count) begin
                if (ping_ms_left == 0 && !req_pending && !(tx_state != 0 && !tx_is_reply)) begin
                    req_pending <= 1; req_seq <= ping_seq_next;
                    ping_ms_left <= ping_interval_ms;
                end
            end else if (!req_pending && !(tx_state != 0 && !tx_is_reply) &&
                         (now_us[31:0] - last_send_us) > ping_timeout_us) begin
                ping_busy <= 0;                                        // all replies due
            end
        end

        // ---------------------------------------------------------- TX
        case (tx_state)
        3'd0: begin
            tx_idx <= 0;
            if (reply_pending) begin
                tx_state <= 3'd1; tx_is_reply <= 1; tx_dst <= reply_dst;
                tx_id <= reply_id; tx_seq <= reply_seq; tx_csum <= reply_csum; tx_dlen <= reply_dlen;
            end else if (req_pending) begin
                tx_state <= 3'd1; tx_is_reply <= 0; tx_dst <= ping_target;
                tx_id <= ping_id; tx_seq <= req_seq; tx_csum <= req_csum; tx_dlen <= ping_size;
            end
        end
        3'd1: if (m_hdr_ready) begin
            tx_state <= 3'd2;
            if (!tx_is_reply) begin                          // timestamp at header acceptance
                send_ts[tx_seq[4:0]] <= now_us[31:0];
                last_send_us <= now_us[31:0];
                ping_sent <= ping_sent + 10'd1;
                ping_seq_next <= tx_seq + 16'd1;
            end
        end
        3'd2: if (m_tready) begin
            if (m_tlast) begin
                tx_state <= 3'd0;
                if (tx_is_reply) begin reply_pending <= 0; echo_tx <= echo_tx + 24'd1; end
                else req_pending <= 0;
            end else begin
                tx_idx <= tx_idx + 11'd1;
                // data bytes of a reply come from RAM: present the address, then wait one cycle
                if (tx_is_reply && tx_idx >= 11'd7) begin
                    mem_raddr <= tx_idx[9:0] - 10'd7;           // address of byte tx_idx+1
                    tx_state <= 3'd3;
                end
            end
        end
        3'd3: tx_state <= 3'd2;                               // mem_q valid next cycle
        default: tx_state <= 3'd0;
        endcase
    end
end

endmodule
