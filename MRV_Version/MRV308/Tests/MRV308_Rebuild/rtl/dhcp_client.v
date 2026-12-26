// MRV308_Rebuild DHCP client (NET-01, NET-06). Verilog-2001.
//
// STATUS: written offline 2026-12-03. 2026-12-04: tb_dhcp_client PASS in Icarus Verilog 13.0; synthesizes in HqFPGA 3.0.5 (-infer_rom off). Not yet on hardware.
// Run tb/tb_dhcp_client.v (Icarus) and a HqFPGA synthesis before use.
//
// Replaces dhcp_endpoint.v from dhcp_fpga_2026-12-03. Same UDP stream
// interface as verilog-ethernet udp_complete (header + 8-bit payload).
// The UDP echo on 8080 and the alternating RX-port search are removed
// (single-port release profile).
//
// Added relative to dhcp_endpoint.v:
//   * Option 12 Host Name (parameter HOSTNAME, default "MRV308_Rebuild")
//   * Option 55 requests 1,3,6,42,51,58,59; parses 6 (DNS), 42 (NTP), 58/59
//   * RENEWING at T1 (unicast to server, ciaddr set), REBINDING at T2
//     (broadcast), address dropped at lease expiry
//   * Exponential backoff 4..64 s with 0..1023 ms LFSR jitter
//   * INIT-REBOOT after link loss/return while a lease is still valid
//   * NAK handling in every requesting state
//   * Optional static fallback after ~3 min without a lease, clearly
//     flagged by addr_source=2; DHCP keeps trying in the background
//   * New XID per transaction, seeded by the GD32 (MAC + boot counter)
module dhcp_client #(
    parameter CLK_HZ       = 62500000,
    parameter [8*32-1:0] HOSTNAME = "MRV308_Rebuild",
    parameter HOSTNAME_LEN = 14          // 1..32
)(
    input  wire        clk,
    input  wire        rst,
    // configuration (from SPI register file, quasi-static)
    input  wire [47:0] mac,
    input  wire [31:0] xid_seed,
    input  wire        link_up,          // from GD32 MDIO poll via register
    input  wire        static_enable,    // allow fallback after DHCP failure
    input  wire        static_only,      // never run DHCP
    input  wire [31:0] static_ip, static_mask, static_gw,
    // UDP RX (only datagrams to port 68 need to be routed here; others drained)
    input  wire        rx_hdr_valid,
    output wire        rx_hdr_ready,
    input  wire [31:0] rx_source_ip, rx_dest_ip,
    input  wire [15:0] rx_source_port, rx_dest_port, rx_length,
    input  wire [7:0]  rx_data,
    input  wire        rx_valid, rx_last, rx_user,
    output wire        rx_ready,
    // UDP TX
    output wire        tx_hdr_valid,
    input  wire        tx_hdr_ready,
    output wire [31:0] tx_source_ip, tx_dest_ip,
    output wire [15:0] tx_source_port, tx_dest_port, tx_length,
    output wire [7:0]  tx_data,
    output wire        tx_valid, tx_last,
    input  wire        tx_ready,
    // status
    output reg  [2:0]  state = 0,
    output wire [1:0]  addr_source,      // 0 none, 1 DHCP, 2 static
    output wire [31:0] local_ip,
    output wire [31:0] subnet_mask,
    output wire [31:0] gateway_ip,
    output reg  [31:0] dns_ip = 0,
    output reg  [31:0] ntp_ip = 0,
    output reg  [31:0] server_ip = 0,
    output reg  [31:0] lease_seconds = 0,
    output reg  [31:0] lease_left = 0,
    output reg  [31:0] t1_left = 0,
    output reg  [31:0] t2_left = 0,
    output reg  [23:0] discover_tx = 0, offer_rx = 0, request_tx = 0,
    output reg  [23:0] ack_rx = 0, nak_rx = 0, bad_rx = 0
);

localparam S_INIT = 3'd0, S_SELECTING = 3'd1, S_REQUESTING = 3'd2, S_BOUND = 3'd3,
           S_RENEWING = 3'd4, S_REBINDING = 3'd5, S_INIT_REBOOT = 3'd6, S_STATIC = 3'd7;

localparam DHCP_LEN = 308;               // fixed BOOTP+options length, zero padded
localparam [8:0] O53  = 9'd240;
localparam [8:0] O61  = 9'd243;
localparam [8:0] O12  = 9'd252;
localparam [8:0] O55  = 9'd254 + HOSTNAME_LEN;
localparam [8:0] O50  = O55 + 9'd9;
localparam TICK = CLK_HZ / 1000;

// ---------------------------------------------------------------- timers
reg [31:0] tick_count = 0;
wire ms = (tick_count == TICK - 1);
reg [9:0]  ms_in_s = 0;
wire sec = ms && (ms_in_s == 999);
reg [16:0] retry_ms = 17'd1000;
reg [2:0]  backoff = 0;
reg [2:0]  tries = 0;
reg [1:0]  fail_cycles = 0;
reg [15:0] lfsr = 16'hACE1;

// ---------------------------------------------------------------- lease state
reg [31:0] lease_ip = 0, lease_mask = 32'hffffff00, lease_gw = 0;
reg [31:0] offered_ip = 0;
reg        static_active = 0;
reg [7:0]  xid_ctr = 0;
wire [31:0] xid = {xid_seed[31:8], xid_seed[7:0] ^ xid_ctr};
reg        link_q = 0;

wire have_lease = (state == S_BOUND) || (state == S_RENEWING) || (state == S_REBINDING);
assign addr_source = have_lease ? 2'd1 : ((static_active || state == S_STATIC) ? 2'd2 : 2'd0);
assign local_ip    = have_lease ? lease_ip   : (addr_source == 2'd2 ? static_ip   : 32'd0);
assign subnet_mask = have_lease ? lease_mask : (addr_source == 2'd2 ? static_mask : 32'hffffff00);
assign gateway_ip  = have_lease ? lease_gw   : (addr_source == 2'd2 ? static_gw   : 32'd0);

// ---------------------------------------------------------------- TX
// A message is described by these registers, captured when it is queued.
reg        send_pending = 0;
reg        m_request = 0;        // 0 DISCOVER, 1 REQUEST
reg        m_bcast_flag = 0;     // BOOTP broadcast flag
reg [31:0] m_ciaddr = 0;
reg        m_opt50 = 0;
reg [31:0] m_req_ip = 0;
reg        m_opt54 = 0;
reg [31:0] m_srv = 0;
reg [31:0] m_src_ip = 0;
reg [31:0] m_dst_ip = 0;
reg [31:0] m_xid = 0;

reg [1:0]  tx_state = 0;         // 0 idle, 1 header, 2 payload
reg [8:0]  tx_index = 0;

wire [8:0] o54  = m_opt50 ? O50 + 9'd6 : O50;
wire [8:0] oend = m_opt54 ? o54 + 9'd6 : o54;

function [7:0] hostname_byte;
    input [5:0] i;
    reg [8*32-1:0] shifted;
    begin
        shifted = HOSTNAME >> (8 * (HOSTNAME_LEN - 1 - i));
        hostname_byte = shifted[7:0];
    end
endfunction

function [7:0] sel32;               // byte k (0 = MSB) of a 32-bit word
    input [31:0] w; input [1:0] k;
    begin
        case (k) 2'd0: sel32 = w[31:24]; 2'd1: sel32 = w[23:16];
                 2'd2: sel32 = w[15:8];  default: sel32 = w[7:0]; endcase
    end
endfunction

function [7:0] sel48;               // byte k (0 = MSB) of the MAC
    input [47:0] w; input [2:0] k;
    begin
        case (k) 3'd0: sel48 = w[47:40]; 3'd1: sel48 = w[39:32]; 3'd2: sel48 = w[31:24];
                 3'd3: sel48 = w[23:16]; 3'd4: sel48 = w[15:8];  default: sel48 = w[7:0]; endcase
    end
endfunction

reg [7:0] tx_byte;
always @* begin
    tx_byte = 8'h00;
    if (tx_index < 9'd240) begin
        case (tx_index)
            9'd0: tx_byte = 8'd1;                 // op BOOTREQUEST
            9'd1: tx_byte = 8'd1;                 // htype Ethernet
            9'd2: tx_byte = 8'd6;                 // hlen
            9'd4, 9'd5, 9'd6, 9'd7: tx_byte = sel32(m_xid, tx_index[1:0]);
            9'd10: tx_byte = m_bcast_flag ? 8'h80 : 8'h00;
            9'd12, 9'd13, 9'd14, 9'd15: tx_byte = sel32(m_ciaddr, tx_index[1:0]);
            9'd236: tx_byte = 8'h63; 9'd237: tx_byte = 8'h82;
            9'd238: tx_byte = 8'h53; 9'd239: tx_byte = 8'h63;
            default: if (tx_index >= 9'd28 && tx_index <= 9'd33)
                         tx_byte = sel48(mac, tx_index - 9'd28);
        endcase
    end else if (tx_index < O61) begin            // 53: message type
        case (tx_index - O53) 9'd0: tx_byte = 8'd53; 9'd1: tx_byte = 8'd1;
                              default: tx_byte = m_request ? 8'd3 : 8'd1; endcase
    end else if (tx_index < O12) begin            // 61: client identifier 01+MAC
        case (tx_index - O61) 9'd0: tx_byte = 8'd61; 9'd1: tx_byte = 8'd7; 9'd2: tx_byte = 8'd1;
                              default: tx_byte = sel48(mac, tx_index - O61 - 9'd3); endcase
    end else if (tx_index < O55) begin            // 12: host name
        case (tx_index - O12) 9'd0: tx_byte = 8'd12; 9'd1: tx_byte = HOSTNAME_LEN;
                              default: tx_byte = hostname_byte(tx_index - O12 - 9'd2); endcase
    end else if (tx_index < O50) begin            // 55: parameter request list
        case (tx_index - O55)
            9'd0: tx_byte = 8'd55; 9'd1: tx_byte = 8'd7; 9'd2: tx_byte = 8'd1; 9'd3: tx_byte = 8'd3;
            9'd4: tx_byte = 8'd6;  9'd5: tx_byte = 8'd42; 9'd6: tx_byte = 8'd51; 9'd7: tx_byte = 8'd58;
            default: tx_byte = 8'd59;
        endcase
    end else if (tx_index < o54) begin            // 50: requested IP
        case (tx_index - O50) 9'd0: tx_byte = 8'd50; 9'd1: tx_byte = 8'd4;
                              default: tx_byte = sel32(m_req_ip, tx_index - O50 - 9'd2); endcase
    end else if (tx_index < oend) begin           // 54: server identifier
        case (tx_index - o54) 9'd0: tx_byte = 8'd54; 9'd1: tx_byte = 8'd4;
                              default: tx_byte = sel32(m_srv, tx_index - o54 - 9'd2); endcase
    end else if (tx_index == oend) begin
        tx_byte = 8'd255;
    end
end

assign tx_hdr_valid   = (tx_state == 2'd1);
assign tx_source_ip   = m_src_ip;
assign tx_dest_ip     = m_dst_ip;
assign tx_source_port = 16'd68;
assign tx_dest_port   = 16'd67;
assign tx_length      = DHCP_LEN + 16'd8;
assign tx_valid       = (tx_state == 2'd2);
assign tx_last        = (tx_index == DHCP_LEN - 1);
assign tx_data        = tx_byte;

// ---------------------------------------------------------------- RX parse
reg        rx_active = 0;
reg        rx_is_dhcp = 0;
reg [15:0] rx_index = 0;
reg        rx_bad = 0;
reg [31:0] rx_peer_ip = 0;
reg [7:0]  boot_op = 0, boot_htype = 0, boot_hlen = 0, msg_type = 0;
reg [31:0] boot_xid = 0, yiaddr = 0, cookie = 0;
reg [47:0] client_mac = 0;
reg [31:0] opt_server = 0, opt_mask = 0, opt_router = 0, opt_lease = 0;
reg [31:0] opt_dns = 0, opt_ntp = 0, opt_t1 = 0, opt_t2 = 0;
reg [7:0]  opt_code = 0, opt_len = 0, opt_pos = 0;
reg [1:0]  opt_state = 0;
reg        opt_end = 0;

wire good_dhcp = boot_op == 8'd2 && boot_htype == 8'd1 && boot_hlen == 8'd6 &&
                 boot_xid == m_xid && client_mac == mac && cookie == 32'h63825363;

assign rx_hdr_ready = !rx_active;
assign rx_ready     = rx_active;

// lease values derived from the ACK being processed
wire [31:0] ack_lease = (opt_lease != 0) ? opt_lease : 32'd3600;
wire [31:0] ack_t1    = (opt_t1 != 0 && opt_t1 < ack_lease) ? opt_t1 : {1'b0, ack_lease[31:1]};
wire [31:0] ack_t2    = (opt_t2 != 0 && opt_t2 < ack_lease) ? opt_t2
                        : (ack_lease - {3'b000, ack_lease[31:3]});          // 0.875 * lease

// retry interval: 4 s << backoff (cap 64 s) + 0..1023 ms jitter
wire [16:0] backoff_ms = (17'd4000 << backoff) + {7'd0, lfsr[9:0]};

// ---------------------------------------------------------------- main
always @(posedge clk) begin
    lfsr <= {lfsr[14:0], lfsr[15] ^ lfsr[13] ^ lfsr[12] ^ lfsr[10]};
    if (rst) begin
        tick_count <= 0; ms_in_s <= 0; retry_ms <= 17'd1000; backoff <= 0; tries <= 0;
        fail_cycles <= 0; state <= static_only ? S_STATIC : S_INIT; static_active <= 0;
        lease_ip <= 0; lease_mask <= 32'hffffff00; lease_gw <= 0; offered_ip <= 0;
        server_ip <= 0; dns_ip <= 0; ntp_ip <= 0; lease_seconds <= 0;
        lease_left <= 0; t1_left <= 0; t2_left <= 0; xid_ctr <= 0; link_q <= 0;
        send_pending <= 0; tx_state <= 0; tx_index <= 0; m_xid <= 0;
        rx_active <= 0; rx_index <= 0;
        discover_tx <= 0; offer_rx <= 0; request_tx <= 0; ack_rx <= 0; nak_rx <= 0; bad_rx <= 0;
    end else begin
        // ---------------- time base
        if (ms) begin
            tick_count <= 0;
            ms_in_s <= (ms_in_s == 999) ? 10'd0 : ms_in_s + 10'd1;
            if (retry_ms != 0) retry_ms <= retry_ms - 17'd1;
        end else begin
            tick_count <= tick_count + 1;
        end
        if (sec && have_lease) begin
            if (lease_left != 0) lease_left <= lease_left - 1;
            if (t1_left != 0)    t1_left    <= t1_left - 1;
            if (t2_left != 0)    t2_left    <= t2_left - 1;
        end

        // ---------------- link edges
        link_q <= link_up;
        if (link_q && !link_up && state != S_STATIC) begin
            send_pending <= 0;                       // nothing is sent while the link is down
        end
        if (!link_q && link_up && state != S_STATIC) begin
            xid_ctr <= xid_ctr + 8'd1; tries <= 0; backoff <= 0; retry_ms <= 17'd50;
            if (have_lease && lease_left > 2) begin
                state <= S_INIT_REBOOT; offered_ip <= lease_ip;
            end else begin
                state <= S_INIT;
            end
        end

        // ---------------- state timers (only while link is up and stable for >1 cycle,
        //                  so they never race the link-edge assignments above)
        if (link_up && link_q && !send_pending && tx_state == 0) begin
            case (state)
            S_INIT: if (retry_ms == 0) begin
                xid_ctr <= xid_ctr + 8'd1; state <= S_SELECTING; tries <= 0;
                send_pending <= 1; m_request <= 0; m_bcast_flag <= 1; m_ciaddr <= 0;
                m_opt50 <= 0; m_opt54 <= 0; m_src_ip <= 0; m_dst_ip <= 32'hffffffff;
                retry_ms <= backoff_ms;
            end
            S_SELECTING: if (retry_ms == 0) begin
                // DISCOVER retransmission. Intervals 4,4,8,16,32,64,64.. s (+0..1 s jitter), so
                // DISCOVERs go out at 0,4,8,16,32,64,128,192.. s. Static fallback (if enabled)
                // at the 192 s one, ~3.2 min after the first DISCOVER (N-6); checked by tb H.
                send_pending <= 1; m_request <= 0; m_bcast_flag <= 1; m_ciaddr <= 0;
                m_opt50 <= 0; m_opt54 <= 0; m_src_ip <= 0; m_dst_ip <= 32'hffffffff;
                retry_ms <= backoff_ms;
                if (backoff != 3'd4) backoff <= backoff + 3'd1;
                else if (fail_cycles != 2'd3) fail_cycles <= fail_cycles + 2'd1;
                if (static_enable && fail_cycles == 2'd2) static_active <= 1;
            end
            S_REQUESTING, S_INIT_REBOOT: if (retry_ms == 0) begin
                if (tries == ((state == S_INIT_REBOOT) ? 3'd2 : 3'd4)) begin
                    state <= S_INIT; retry_ms <= 17'd1000; backoff <= 0;
                end else begin
                    send_pending <= 1; m_request <= 1; m_bcast_flag <= 1; m_ciaddr <= 0;
                    m_opt50 <= 1; m_req_ip <= offered_ip;
                    m_opt54 <= (state == S_REQUESTING); m_srv <= server_ip;
                    m_src_ip <= 0; m_dst_ip <= 32'hffffffff;
                    tries <= tries + 3'd1; retry_ms <= backoff_ms;
                end
            end
            S_BOUND: if (t1_left == 0) begin
                state <= S_RENEWING; xid_ctr <= xid_ctr + 8'd1; retry_ms <= 0;
            end
            S_RENEWING, S_REBINDING: begin
                if (lease_left == 0) begin
                    state <= S_INIT; retry_ms <= 17'd1000; backoff <= 0;        // address dropped
                end else if (state == S_RENEWING && t2_left == 0) begin
                    state <= S_REBINDING; xid_ctr <= xid_ctr + 8'd1; retry_ms <= 0;
                end else if (retry_ms == 0) begin
                    send_pending <= 1; m_request <= 1; m_bcast_flag <= 0; m_ciaddr <= lease_ip;
                    m_opt50 <= 0; m_opt54 <= 0;
                    m_src_ip <= lease_ip;
                    m_dst_ip <= (state == S_RENEWING) ? server_ip : 32'hffffffff;
                    retry_ms <= 17'd60000;                                       // RFC 2131 4.4.5 lower bound
                end
            end
            default: ;
            endcase
        end

        // ---------------- transmitter
        case (tx_state)
        2'd0: begin
            tx_index <= 0;
            if (send_pending && link_up) begin
                tx_state <= 2'd1; send_pending <= 0; m_xid <= xid;
                if (m_request) request_tx <= request_tx + 24'd1;
                else           discover_tx <= discover_tx + 24'd1;
            end
        end
        2'd1: if (tx_hdr_ready) tx_state <= 2'd2;
        2'd2: if (tx_ready) begin
            if (tx_last) tx_state <= 2'd0;
            else         tx_index <= tx_index + 9'd1;
        end
        default: tx_state <= 2'd0;
        endcase

        // ---------------- receiver
        if (rx_hdr_valid && rx_hdr_ready) begin
            rx_active <= 1; rx_index <= 0; rx_bad <= 0; rx_peer_ip <= rx_source_ip;
            rx_is_dhcp <= (rx_source_port == 16'd67) && (rx_dest_port == 16'd68);
            boot_op <= 0; boot_htype <= 0; boot_hlen <= 0; boot_xid <= 0; yiaddr <= 0;
            client_mac <= 0; cookie <= 0; msg_type <= 0;
            opt_server <= 0; opt_mask <= 0; opt_router <= 0; opt_lease <= 0;
            opt_dns <= 0; opt_ntp <= 0; opt_t1 <= 0; opt_t2 <= 0;
            opt_state <= 0; opt_end <= 0; opt_pos <= 0; opt_code <= 0; opt_len <= 0;
        end
        if (rx_valid && rx_ready) begin
            rx_index <= rx_index + 16'd1;
            rx_bad <= rx_bad | rx_user;
            if (rx_is_dhcp) begin
                case (rx_index)
                    16'd0: boot_op <= rx_data; 16'd1: boot_htype <= rx_data; 16'd2: boot_hlen <= rx_data;
                    default: ;
                endcase
                if (rx_index >= 4   && rx_index <= 7)   boot_xid   <= {boot_xid[23:0], rx_data};
                if (rx_index >= 16  && rx_index <= 19)  yiaddr     <= {yiaddr[23:0], rx_data};
                if (rx_index >= 28  && rx_index <= 33)  client_mac <= {client_mac[39:0], rx_data};
                if (rx_index >= 236 && rx_index <= 239) cookie     <= {cookie[23:0], rx_data};
                if (rx_index >= 240 && !opt_end) begin
                    case (opt_state)
                    2'd0: begin
                        if (rx_data == 8'd255) opt_end <= 1;
                        else if (rx_data != 8'd0) begin opt_code <= rx_data; opt_state <= 2'd1; end
                    end
                    2'd1: begin opt_len <= rx_data; opt_pos <= 0; opt_state <= (rx_data == 0) ? 2'd0 : 2'd2; end
                    2'd2: begin
                        if (opt_code == 8'd53 && opt_pos == 0) msg_type <= rx_data;
                        if (opt_pos < 4) case (opt_code)          // first 4 bytes = first address/value
                            8'd1:  opt_mask   <= {opt_mask[23:0],   rx_data};
                            8'd3:  opt_router <= {opt_router[23:0], rx_data};
                            8'd6:  opt_dns    <= {opt_dns[23:0],    rx_data};
                            8'd42: opt_ntp    <= {opt_ntp[23:0],    rx_data};
                            8'd51: opt_lease  <= {opt_lease[23:0],  rx_data};
                            8'd54: opt_server <= {opt_server[23:0], rx_data};
                            8'd58: opt_t1     <= {opt_t1[23:0],     rx_data};
                            8'd59: opt_t2     <= {opt_t2[23:0],     rx_data};
                            default: ;
                        endcase
                        opt_pos <= opt_pos + 8'd1;
                        if (opt_pos == opt_len - 8'd1) opt_state <= 2'd0;
                    end
                    default: opt_state <= 2'd0;
                    endcase
                end
            end
            if (rx_last) begin
                rx_active <= 0;
                if (rx_is_dhcp) begin
                    if (rx_bad || rx_user || rx_index < 16'd240 || !good_dhcp) begin
                        bad_rx <= bad_rx + 24'd1;
                    end else if (msg_type == 8'd2 && state == S_SELECTING && yiaddr != 0) begin   // OFFER
                        offer_rx <= offer_rx + 24'd1;
                        offered_ip <= yiaddr;
                        server_ip <= (opt_server != 0) ? opt_server : rx_peer_ip;
                        state <= S_REQUESTING; tries <= 0; retry_ms <= 0; backoff <= 0;
                    end else if (msg_type == 8'd5 &&
                                 (((state == S_REQUESTING) && (opt_server == 0 || opt_server == server_ip)) ||
                                  state == S_INIT_REBOOT || state == S_RENEWING || state == S_REBINDING)) begin // ACK
                        ack_rx <= ack_rx + 24'd1;
                        lease_ip   <= (yiaddr != 0) ? yiaddr : offered_ip;
                        lease_mask <= (opt_mask != 0) ? opt_mask : 32'hffffff00;
                        lease_gw   <= opt_router;
                        if (opt_server != 0) server_ip <= opt_server;
                        else if (state == S_INIT_REBOOT) server_ip <= rx_peer_ip;
                        dns_ip <= opt_dns; ntp_ip <= opt_ntp;
                        lease_seconds <= ack_lease; lease_left <= ack_lease;
                        t1_left <= ack_t1; t2_left <= ack_t2;
                        state <= S_BOUND; static_active <= 0; fail_cycles <= 0; backoff <= 0;
                        send_pending <= 0;
                    end else if (msg_type == 8'd6 && (state == S_REQUESTING || state == S_INIT_REBOOT ||
                                                      state == S_RENEWING || state == S_REBINDING)) begin // NAK
                        nak_rx <= nak_rx + 24'd1;
                        state <= S_INIT; retry_ms <= 17'd1000; backoff <= 0; send_pending <= 0;
                    end
                end
            end
        end
    end
end

endmodule
