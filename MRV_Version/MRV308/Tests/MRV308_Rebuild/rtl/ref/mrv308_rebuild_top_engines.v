// MRV308_Rebuild FPGA top level, single-port release profile (ARC-04, OPT-04). Verilog-2001.
//
// STATUS: REFERENCE ONLY, superseded 2026-12-04 by rtl/mrv308_rebuild_top.v (soft CPU, docs/01 §8.5).
// Kept because its register map and the engines it wires are the behaviour the firmware in
// fpga_fw/ reproduces. Packs at 29708/12032 LE (docs/01 §8.4); never placed or timed.
//
// Data path (docs/01 §3):
//   RGMII RX -> IDDR -> eth_mac_1g RX (rx_clk) -> fast_path (divert armed iperf3 stream)
//     -> axis_async_fifo 2 KiB (rx_clk -> core_clk) -> eth_axis_rx -> udp_complete (ARP/IPv4/UDP)
//        UDP : udp_rx_demux -> dhcp_client (68) | udp_mailbox (GD32 ports) | drop
//        IP  : ip_rx_demux2 -> icmp_engine (1) | tcp_engine (6) | drop
//   TX: dhcp_client + udp_mailbox -> udp_tx_arb2 ; icmp_engine + tcp_engine -> ip_tx_arb2
//     -> udp_complete -> eth_axis_tx -> axis_async_fifo 2 KiB frame mode (core -> gtx)
//     -> fast_path arbiter (slow path first) -> eth_mac_1g TX -> ODDR -> RGMII TX
//   GD32: spi_regs_slave (CS = P8) <-> register file below.
// Second port: PHY3 TX pins are driven idle-low; its RX pins are not used (release profile).
//
// Clocks: E1 = 25 MHz CLKOUT of U6 (historical port name clk_125mhz) -> PLL 125 MHz gtx_clk;
// core_clk = gtx/2 (register core_divide, named in the SDC); rx_clk = PHY RXC (M1).
// Instance and register names clock_generator and core_divide are referenced by timing.sdc.
//
// ============================================================================ REGISTER MAP
// Byte addresses, big-endian words. 8-byte "pairs" (marked P) are latched together when the
// byte at the pair base is read: read them as 8 bytes starting at the base. Other words are
// latched when their first byte is read, so a 4-byte read is atomic. FIFO region
// 0x1000-0x1FFF does not auto-increment (spi_regs_slave).
//  0x0000 R  "MRB1"                     0x0004 R  BUILD_ID            0x0008 R  BUILD_UNIX
//  0x000C R  {FEATURES16, STATIC_LE16}  0x0010 R  {STATIC_EBR8, STATIC_PLL8, RESET_EPOCH16}
//  0x0014 R  {CLOCK_STATUS8,0,0,0}  b0 PLL lock, b1 PLL lost*, b2 rx_clk alive, b3 rx_clk lost*
//         W  any byte: clear the * sticky bits
//  0x0018 RP UPTIME_US {16'0, up[47:32]}, 0x001C up[31:0]
//  0x0020 R  SNAP_UPTIME hi, 0x0024 lo (latched by the SPI SNAPSHOT command 0x5A)
//  0x0028 R  {EVENTS8,0,0,0} (also SPI command 0x3C, which clears the sticky bits it returns)
//            b0 TCP attention (any slot flag or RX data), b1 mailbox RX full, b2 ping result*,
//            b3 fast path stopped, b4 DHCP state changed*, b5 clock fault*
//  0x0100 RW MAC[47:16]                 0x0104 RW {MAC[15:0], NET_CTRL8, HOSTNAME_LEN8(R)}
//            NET_CTRL b0 network enable (reset release), b1 static fallback, b2 static only,
//            b3 link up, b4-5 speed, b6 full duplex (written by the GD32 from MDIO)
//  0x0108-0x0127 R HOSTNAME (build constant "MRV308_Rebuild", zero padded)
//  0x0128 RW STATIC_IP   0x012C RW STATIC_MASK   0x0130 RW STATIC_GW   0x0134 RW {BOOT_COUNT16,0}
//  0x0140 R  {DHCP_STATE8, ADDR_SOURCE8, 0}  0x0144 IP  0x0148 MASK  0x014C GW  0x0150 DNS
//  0x0154 R  NTP  0x0158 SERVER_ID  0x015C LEASE_S  0x0160 T1_LEFT  0x0164 T2_LEFT  0x0168 LEASE_LEFT
//  0x016C R  DISCOVER_TX 0x0170 OFFER_RX 0x0174 REQUEST_TX 0x0178 ACK_RX 0x017C NAK_RX 0x0180 BAD_RX
//  0x0200.. R counters, see `cnt_word` below (byte basis: dst MAC .. FCS; no preamble/IFG)
//  0x0400+8n R TCP slot n {STATE8, FLAGS8, RX_AVAIL16}, +4 {TX_FREE16, 0}
//  0x0440 R  window {SLOT8, STATE8, OUR_WS8, PEER_WS8} 0x0444 PEER_IP 0x0448 {PEER_PORT, LOCAL_PORT}
//  0x044C R  SND_UNA 0x0450 SND_NXT 0x0454 RCV_NXT 0x0458 {PEER_WND, PEER_MSS} 0x045C {RETX8,0}
//  0x0480 RW CMD_IP  0x0484 RW {CMD_PORT, CMD_LPORT}  0x0488 RW FP_SND_NXT  0x048C RW FP_RCV_NXT
//  0x0490 W  TX_COMMIT (slot in b2:0)   0x0491 W CMD {slot b5:3, code b2:0}   0x0492 R CMD_BUSY
//  0x0500 RW {HTTP_PORT, IPERF_PORT}    0x0504 RW {LISTEN8: b0 http, b1 iperf, b2 DATA_EXPECT, 0}
//  0x0508 RW {IDLE_NEW_MS, IDLE_KA_MS}  0x050C RW {RTO_INIT_MS, RTO_MAX_RETRIES8, 0}
//  0x0600 RW {MBX_PORT_A, MBX_PORT_B}   0x0604 R {RX_FULL8, 0, RX_LEN16}  0x0608 R RX_PEER_IP
//  0x060C R  {RX_PEER_PORT, RX_LOCAL_PORT}  0x0610 W RX_DONE   0x0614 RW TX_PEER_IP
//  0x0618 RW {TX_PEER_PORT, TX_LOCAL_PORT}  0x061C W TX_GO / R {0, TX_BUSY8, TX_LEN16}
//  0x0620 R  RX_BAD   0x0624 R RX_DROPPED (mailbox full)
//  0x0700 RW PING_TARGET 0x0704 RW {ID, SIZE} 0x0708 RW {COUNT, INTERVAL_MS} 0x070C RW TIMEOUT_US
//  0x0710 W  GO, 0x0711 W STOP, 0x0712 R BUSY   0x0714 R {SENT, RECEIVED}  0x0718 R {LATE, DUP}
//  0x071C R  {RES_COUNT8, 0, RES_SEQ16}  0x0720 R RES_RTT_US  0x0724 W RES_POP  0x0728 R {OVERFLOW,0}
//  0x072C R  ECHO_RX 0x0730 ECHO_TX 0x0734 DROP_BUSY 0x0738 DROP_OVERSIZE 0x073C DROP_BADSUM
//  0x0800 RW {FP_MODE8, FP_FLAGS8 (b0 OUR_WS, b1 PCOUNT64), FP_PEER_WS8, 0}
//  0x0804 RW PEER_MAC[47:16] 0x0808 RW {PEER_MAC[15:0],0} 0x080C RW PEER_IP 0x0810 RW {LPORT, PPORT}
//  0x0814 RW SND_NXT 0x0818 RW RCV_NXT 0x081C RW {MSS, PEER_WND} 0x0820 RW {UDP_LEN, 0}
//  0x0824 RW RATE_Q16  0x0828 RW WIN_CAP  0x082C RW MAX_MS  0x0830 RW UDP_SEC0
//  0x0834 RW {ENABLE8, 0, 0, 0}   0x0835 W STOP
//  0x0840 R  {STATE8, REASON8, 0}  0x0844 SND_UNA 0x0848 SND_MAX 0x084C RCV_NXT
//  0x0850 RP TX_PAYLOAD (40-bit)   0x0858 RP RX_PAYLOAD (40-bit)
//  0x0860 TX_FRAMES 0x0864 RETX_SEGS 0x0868 FAST_RETX 0x086C RTO_EVENTS 0x0870 TX_BUSY_CYCLES
//  0x0874 RX_FRAMES 0x0878 RX_OOO 0x087C RX_BAD 0x0880 UDP_PACKETS 0x0884 UDP_LOST 0x0888 UDP_OOO
//  0x088C JITTER_Q16
//  0x0890 R  {SEEN_VALID8, 0, PEER_MAC[47:32]}  0x0894 R PEER_MAC[31:0]: Ethernet source of the
//            last IP/UDP packet from FP PEER_IP (next-hop MAC for the fast path)
//  0x1000+0x100n  TCP slot n ring: read = pop RX byte, write = push TX byte
//  0x1800         mailbox: read = pop RX payload byte, write = push TX payload byte
`include "build_info.vh"                          // generated by build/run_build.ps1
module mrv308_rebuild_top #(
    parameter [31:0] BUILD_ID   = `MRV_BUILD_ID,
    parameter [31:0] BUILD_UNIX = `MRV_BUILD_UNIX,
    // Post-route figures are only known after the build. They read 0 unless a second pass
    // sets them; the authoritative values travel in the image manifest (docs/02 §3) keyed
    // by BUILD_ID, and the GD32 reports them from there (MON-02).
    parameter [15:0] STATIC_LE  = `MRV_STATIC_LE,
    parameter [7:0]  STATIC_EBR = `MRV_STATIC_EBR,
    parameter [7:0]  STATIC_PLL = 8'd1
)(
    input  wire       clk_125mhz,                 // E1: 25 MHz from U6 CLKOUT (name is historical)
    input  wire       phy0_rx_clk,
    input  wire [3:0] phy0_rxd,
    input  wire       phy0_rx_ctl,
    output wire       phy0_tx_clk,
    output wire [3:0] phy0_txd,
    output wire       phy0_tx_ctl,
    output wire       phy1_tx_clk,                // second port: held idle in this profile
    output wire [3:0] phy1_txd,
    output wire       phy1_tx_ctl,
    input  wire       spi_sck,
    input  wire       spi_mosi,
    input  wire       spi_cs_n,                   // P8 <- GD32 PA4
    inout  wire       spi_miso
);

localparam [8*32-1:0] HOSTNAME = "MRV308_Rebuild";
localparam            HOSTNAME_LEN = 14;
localparam [15:0]     FEATURES = 16'h0004 | (16'd7 << 3);   // b2 fast path, b3-6 slots-1 = 7

// ============================================================================ clocks, resets
wire gtx_clk, core_clk, rx_clk, pll_clk, pll_locked;
`ifdef MRV308_SIM
mrv_pll_model clock_generator(.CLKI(clk_125mhz), .CLKOP(pll_clk), .LOCK(pll_locked));
`else
pll clock_generator(.CLKI(clk_125mhz), .CLKOP(pll_clk), .LOCK(pll_locked));
`endif
xsDCC tx_clock(.CLKI(pll_clk), .CE(1'b1), .CLKO(gtx_clk));
reg core_divide = 0;
always @(posedge gtx_clk) core_divide <= ~core_divide;
xsDCC core_clock(.CLKI(core_divide), .CE(1'b1), .CLKO(core_clk));
xsDCC rx_clock0(.CLKI(phy0_rx_clk), .CE(1'b1), .CLKO(rx_clk));

reg [18:0] reset_counter = 0;
always @(posedge core_clk)
    if (!pll_locked) reset_counter <= 0;
    else if (!(&reset_counter)) reset_counter <= reset_counter + 19'd1;
wire rst_core = !(&reset_counter) || !pll_locked;

wire rst_tx, rst_rx;
sync_reset #(.N(4)) sr_tx(.clk(gtx_clk), .rst(rst_core), .out(rst_tx));
sync_reset #(.N(4)) sr_rx(.clk(rx_clk),  .rst(rst_core), .out(rst_rx));

// network stack reset: held until the GD32 has written MAC/hostname/config and sets NET_CTRL b0
wire [7:0] net_ctrl;
reg        rst_net = 1;
always @(posedge core_clk) rst_net <= rst_core || !net_ctrl[0];

// ============================================================================ time base (core)
reg [6:0]  us_acc = 0;                            // 62.5 cycles per us: add 2, wrap at 125
reg [47:0] uptime_us = 0;
reg [9:0]  ms_div = 0;
reg        ms_tick = 0;
always @(posedge core_clk) begin
    ms_tick <= 0;
    if (us_acc >= 7'd123) begin
        us_acc <= us_acc + 7'd2 - 7'd125; uptime_us <= uptime_us + 48'd1;
        if (ms_div == 10'd999) begin ms_div <= 0; ms_tick <= 1; end else ms_div <= ms_div + 10'd1;
    end else us_acc <= us_acc + 7'd2;
end

// ============================================================================ RGMII + MAC
wire [7:0] gmii_rxd; wire [1:0] gmii_rxc;
wire [7:0] gmii_txd; wire gmii_tx_en, gmii_tx_er;
genvar k;
generate for (k = 0; k < 4; k = k + 1) begin : rio
    xsIDDRX1 i0(.D(phy0_rxd[k]), .SCLK(rx_clk), .RST(rst_rx), .Q0(gmii_rxd[k]), .Q1(gmii_rxd[k+4]));
    xsODDR   o0(.D0(gmii_txd[k]), .D1(gmii_txd[k+4]), .SCLK(gtx_clk), .RST(rst_tx), .Q(phy0_txd[k]));
end endgenerate
xsIDDRX1 ic0(.D(phy0_rx_ctl), .SCLK(rx_clk), .RST(rst_rx), .Q0(gmii_rxc[0]), .Q1(gmii_rxc[1]));
xsODDR   oc0(.D0(gmii_tx_en), .D1(gmii_tx_en ^ gmii_tx_er), .SCLK(gtx_clk), .RST(rst_tx), .Q(phy0_tx_ctl));
xsODDR   clk0(.D0(1'b1), .D1(1'b0), .SCLK(gtx_clk), .RST(1'b0), .Q(phy0_tx_clk));
assign phy1_tx_clk = 1'b0;
assign phy1_txd    = 4'd0;
assign phy1_tx_ctl = 1'b0;

wire [7:0] mac_rx_tdata; wire mac_rx_tvalid, mac_rx_tlast, mac_rx_tuser;
wire [7:0] mac_tx_tdata; wire mac_tx_tvalid, mac_tx_tready, mac_tx_tlast, mac_tx_tuser;
wire       mac_tx_start, mac_rx_bad_frame, mac_rx_bad_fcs;

eth_mac_1g #(.DATA_WIDTH(8), .ENABLE_PADDING(1), .MIN_FRAME_LENGTH(64),
             .PTP_TS_ENABLE(0), .PFC_ENABLE(0), .PAUSE_ENABLE(0)) mac (
    .rx_clk(rx_clk), .rx_rst(rst_rx), .tx_clk(gtx_clk), .tx_rst(rst_tx),
    .tx_axis_tdata(mac_tx_tdata), .tx_axis_tvalid(mac_tx_tvalid), .tx_axis_tready(mac_tx_tready),
    .tx_axis_tlast(mac_tx_tlast), .tx_axis_tuser(mac_tx_tuser),
    .rx_axis_tdata(mac_rx_tdata), .rx_axis_tvalid(mac_rx_tvalid), .rx_axis_tlast(mac_rx_tlast),
    .rx_axis_tuser(mac_rx_tuser),
    .gmii_rxd(gmii_rxd), .gmii_rx_dv(gmii_rxc[0]), .gmii_rx_er(gmii_rxc[0] ^ gmii_rxc[1]),
    .gmii_txd(gmii_txd), .gmii_tx_en(gmii_tx_en), .gmii_tx_er(gmii_tx_er),
    .tx_ptp_ts(96'd0), .rx_ptp_ts(96'd0), .tx_axis_ptp_ts(), .tx_axis_ptp_ts_tag(), .tx_axis_ptp_ts_valid(),
    .tx_lfc_req(1'b0), .tx_lfc_resend(1'b0), .rx_lfc_en(1'b0), .rx_lfc_req(), .rx_lfc_ack(1'b0),
    .tx_pfc_req(8'd0), .tx_pfc_resend(1'b0), .rx_pfc_en(8'd0), .rx_pfc_req(), .rx_pfc_ack(8'd0),
    .tx_lfc_pause_en(1'b0), .tx_pause_req(1'b0), .tx_pause_ack(),
    .rx_clk_enable(1'b1), .tx_clk_enable(1'b1), .rx_mii_select(1'b0), .tx_mii_select(1'b0),
    .tx_start_packet(mac_tx_start), .tx_error_underflow(), .rx_start_packet(),
    .rx_error_bad_frame(mac_rx_bad_frame), .rx_error_bad_fcs(mac_rx_bad_fcs),
    .stat_tx_mcf(), .stat_rx_mcf(), .stat_tx_lfc_pkt(), .stat_tx_lfc_xon(), .stat_tx_lfc_xoff(),
    .stat_tx_lfc_paused(), .stat_tx_pfc_pkt(), .stat_tx_pfc_xon(), .stat_tx_pfc_xoff(),
    .stat_tx_pfc_paused(), .stat_rx_lfc_pkt(), .stat_rx_lfc_xon(), .stat_rx_lfc_xoff(),
    .stat_rx_lfc_paused(), .stat_rx_pfc_pkt(), .stat_rx_pfc_xon(), .stat_rx_pfc_xoff(), .stat_rx_pfc_paused(),
    .cfg_ifg(8'd12), .cfg_tx_enable(1'b1), .cfg_rx_enable(1'b1),
    .cfg_mcf_rx_eth_dst_mcast(48'd0), .cfg_mcf_rx_check_eth_dst_mcast(1'b0),
    .cfg_mcf_rx_eth_dst_ucast(48'd0), .cfg_mcf_rx_check_eth_dst_ucast(1'b0),
    .cfg_mcf_rx_eth_src(48'd0), .cfg_mcf_rx_check_eth_src(1'b0), .cfg_mcf_rx_eth_type(16'd0),
    .cfg_mcf_rx_opcode_lfc(16'd0), .cfg_mcf_rx_check_opcode_lfc(1'b0),
    .cfg_mcf_rx_opcode_pfc(16'd0), .cfg_mcf_rx_check_opcode_pfc(1'b0),
    .cfg_mcf_rx_forward(1'b0), .cfg_mcf_rx_enable(1'b0),
    .cfg_tx_lfc_eth_dst(48'd0), .cfg_tx_lfc_eth_src(48'd0), .cfg_tx_lfc_eth_type(16'd0),
    .cfg_tx_lfc_opcode(16'd0), .cfg_tx_lfc_en(1'b0), .cfg_tx_lfc_quanta(16'd0), .cfg_tx_lfc_refresh(16'd0),
    .cfg_tx_pfc_eth_dst(48'd0), .cfg_tx_pfc_eth_src(48'd0), .cfg_tx_pfc_eth_type(16'd0),
    .cfg_tx_pfc_opcode(16'd0), .cfg_tx_pfc_en(1'b0), .cfg_tx_pfc_quanta(128'd0), .cfg_tx_pfc_refresh(128'd0),
    .cfg_rx_lfc_opcode(16'd0), .cfg_rx_lfc_en(1'b0), .cfg_rx_pfc_opcode(16'd0), .cfg_rx_pfc_en(1'b0)
);

// ---- MAC counters (MON-05). Bytes: destination MAC .. FCS inclusive.
reg [15:0] mrx_len = 0;
reg [23:0] mrx_frames = 0, mrx_fcs = 0, mrx_err = 0, mrx_fifo_drop = 0;
reg [31:0] mrx_bytes = 0;
wire       rxf_overflow;
always @(posedge rx_clk) begin
    if (mac_rx_tvalid) begin
        mrx_len <= mac_rx_tlast ? 16'd0 : mrx_len + 16'd1;
        if (mac_rx_tlast && !mac_rx_tuser) begin
            mrx_frames <= mrx_frames + 24'd1;
            mrx_bytes  <= mrx_bytes + {16'd0, mrx_len} + 32'd5;              // +1 last byte, +4 FCS
        end
    end
    if (mac_rx_bad_fcs) mrx_fcs <= mrx_fcs + 24'd1;
    else if (mac_rx_bad_frame) mrx_err <= mrx_err + 24'd1;
    if (rxf_overflow) mrx_fifo_drop <= mrx_fifo_drop + 24'd1;
end
reg [15:0] mtx_len = 0;
reg [23:0] mtx_frames = 0;
reg [31:0] mtx_bytes = 0;
always @(posedge gtx_clk) begin
    if (mac_tx_tvalid && mac_tx_tready) begin
        mtx_len <= mac_tx_tlast ? 16'd0 : mtx_len + 16'd1;
        if (mac_tx_tlast) begin
            mtx_frames <= mtx_frames + 24'd1;
            // MAC pads to 60 bytes, then appends the 4-byte FCS
            mtx_bytes <= mtx_bytes + ((mtx_len + 16'd1 < 16'd60) ? 32'd64 : {16'd0, mtx_len} + 32'd5);
        end
    end
end
wire [127:0] rxc_core;
wire [55:0]  txc_core;
cdc_bundle #(.W(128)) cdc_rxc(.s_clk(rx_clk),  .s_data({mrx_frames, mrx_bytes, mrx_fcs, mrx_err, mrx_fifo_drop}),
                               .m_clk(core_clk), .m_data(rxc_core));
cdc_bundle #(.W(56))  cdc_txc(.s_clk(gtx_clk), .s_data({mtx_frames, mtx_bytes}), .m_clk(core_clk), .m_data(txc_core));

// rx_clk liveness (clock status): a divided rx_clk toggle observed from core_clk
reg [5:0] rx_div = 0;
always @(posedge rx_clk) rx_div <= rx_div + 6'd1;
reg [2:0] rx_div_s = 0;
reg [10:0] rx_quiet = 0;
always @(posedge core_clk) begin
    rx_div_s <= {rx_div_s[1:0], rx_div[5]};
    if (rx_div_s[2] != rx_div_s[1]) rx_quiet <= 0;
    else if (!(&rx_quiet)) rx_quiet <= rx_quiet + 11'd1;
end
wire rx_alive = !(&rx_quiet);

// ============================================================================ register storage
// writable words (index -> address in the map above)
localparam NW = 35;
reg [31:0] wreg [0:NW-1];
wire [47:0] net_mac     = {wreg[0], wreg[1][31:16]};
assign      net_ctrl    = wreg[1][15:8];
wire [31:0] static_ip   = wreg[2], static_mask = wreg[3], static_gw = wreg[4];
wire [15:0] boot_count  = wreg[5][31:16];
wire [31:0] cmd_ip      = wreg[6];
wire [15:0] cmd_port    = wreg[7][31:16], cmd_lport = wreg[7][15:0];
wire [31:0] tcp_fp_snd  = wreg[8], tcp_fp_rcv = wreg[9];
wire [15:0] http_port   = wreg[10][31:16], iperf_port = wreg[10][15:0];
wire [7:0]  listen      = wreg[11][31:24];
wire [15:0] idle_new_ms = wreg[12][31:16], idle_ka_ms = wreg[12][15:0];
wire [15:0] rto_init_ms = wreg[13][31:16];
wire [2:0]  rto_max     = wreg[13][10:8];
wire [15:0] mbx_port_a  = wreg[14][31:16], mbx_port_b = wreg[14][15:0];
wire [31:0] mbx_tx_ip   = wreg[15];
wire [15:0] mbx_tx_pport = wreg[16][31:16], mbx_tx_lport = wreg[16][15:0];
wire [31:0] ping_target = wreg[17];
wire [15:0] ping_id     = wreg[18][31:16];
wire [10:0] ping_size   = wreg[18][10:0];
wire [9:0]  ping_count  = wreg[19][25:16];
wire [15:0] ping_interval = wreg[19][15:0];
wire [31:0] ping_timeout = wreg[20];
wire [2:0]  fp_mode     = wreg[21][26:24];
wire        fp_our_ws   = wreg[21][16], fp_pcount64 = wreg[21][17];
wire [3:0]  fp_peer_ws  = wreg[21][11:8];
wire [47:0] fp_peer_mac = {wreg[22], wreg[23][31:16]};
wire [31:0] fp_peer_ip  = wreg[24];
wire [15:0] fp_lport    = wreg[25][31:16], fp_pport = wreg[25][15:0];
wire [31:0] fp_snd      = wreg[26], fp_rcv = wreg[27];
wire [15:0] fp_mss      = wreg[28][31:16], fp_peer_wnd = wreg[28][15:0];
wire [15:0] fp_udp_len  = wreg[29][31:16];
wire [16:0] fp_rate     = wreg[30][16:0];
wire [23:0] fp_win_cap  = wreg[31][23:0];
wire [31:0] fp_max_ms   = wreg[32], fp_sec0 = wreg[33];
wire        fp_enable   = wreg[34][24];

function integer widx;                            // word address -> wreg index, -1 = not writable
    input [11:0] a;
    begin
        case (a[11:2])
            10'h040: widx = 0;  10'h041: widx = 1;  10'h04A: widx = 2;  10'h04B: widx = 3;
            10'h04C: widx = 4;  10'h04D: widx = 5;  10'h120: widx = 6;  10'h121: widx = 7;
            10'h122: widx = 8;  10'h123: widx = 9;  10'h140: widx = 10; 10'h141: widx = 11;
            10'h142: widx = 12; 10'h143: widx = 13; 10'h180: widx = 14; 10'h185: widx = 15;
            10'h186: widx = 16; 10'h1C0: widx = 17; 10'h1C1: widx = 18; 10'h1C2: widx = 19;
            10'h1C3: widx = 20; 10'h200: widx = 21; 10'h201: widx = 22; 10'h202: widx = 23;
            10'h203: widx = 24; 10'h204: widx = 25; 10'h205: widx = 26; 10'h206: widx = 27;
            10'h207: widx = 28; 10'h208: widx = 29; 10'h209: widx = 30; 10'h20A: widx = 31;
            10'h20B: widx = 32; 10'h20C: widx = 33; 10'h20D: widx = 34;
            default: widx = -1;
        endcase
    end
endfunction

// ============================================================================ SPI slave
wire [15:0] bus_addr; wire bus_rd, bus_pop, bus_wr, spi_snapshot, ev_clear;
wire [7:0]  bus_wdata, ev_clear_mask;
reg  [7:0]  bus_rdata = 0;
reg  [7:0]  events_q;
wire        miso_o, miso_oe;
wire [15:0] spi_trans, spi_abort;
spi_regs_slave spi (
    .clk(core_clk), .rst(rst_core),
    .spi_sck(spi_sck), .spi_mosi(spi_mosi), .spi_cs_n(spi_cs_n), .spi_miso(miso_o), .spi_miso_oe(miso_oe),
    .bus_addr(bus_addr), .bus_rd(bus_rd), .bus_rdata(bus_rdata), .bus_pop(bus_pop),
    .bus_wr(bus_wr), .bus_wdata(bus_wdata), .snapshot(spi_snapshot),
    .events(events_q), .events_clear(ev_clear), .events_clear_mask(ev_clear_mask),
    .transactions(spi_trans), .aborted(spi_abort)
);
assign spi_miso = miso_oe ? miso_o : 1'bz;

// write strobes
wire wr_any        = bus_wr && (bus_addr[15:12] == 4'h0);
wire st_clk_clear  = wr_any && (bus_addr[11:2] == 10'h005);
wire st_tx_commit  = wr_any && (bus_addr[11:0] == 12'h490);
wire st_tcp_cmd    = wr_any && (bus_addr[11:0] == 12'h491);
wire st_mbx_done   = wr_any && (bus_addr[11:0] == 12'h610);
wire st_mbx_go     = wr_any && (bus_addr[11:0] == 12'h61C);
wire st_ping_go    = wr_any && (bus_addr[11:0] == 12'h710);
wire st_ping_stop  = wr_any && (bus_addr[11:0] == 12'h711);
wire st_ping_pop   = wr_any && (bus_addr[11:0] == 12'h724);
wire st_fp_stop    = wr_any && (bus_addr[11:0] == 12'h835);
wire fifo_tcp      = (bus_addr[15:11] == 5'b00010);           // 0x1000-0x17FF
wire fifo_mbx      = (bus_addr[15:8]  == 8'h18);
wire [2:0] fifo_slot = bus_addr[10:8];

integer wi, wk;
always @(posedge core_clk) begin
    if (rst_core) begin
        for (wi = 0; wi < NW; wi = wi + 1) wreg[wi] <= 32'd0;
        wreg[1]  <= {16'h0308, 8'h00, 8'h00};
        wreg[0]  <= 32'h024D5256;                  // test MAC until the GD32 writes the board MAC
        wreg[3]  <= 32'hFFFFFF00;
        wreg[10] <= {16'd80, 16'd5201};
        wreg[12] <= {16'd5000, 16'd30000};
        wreg[13] <= {16'd200, 8'd6, 8'd0};
        wreg[18] <= {16'h4D52, 16'd56};
        wreg[19] <= {16'd4, 16'd1000};
        wreg[20] <= 32'd1000000;
        wreg[28] <= {16'd1460, 16'd0};
        wreg[29] <= {16'd1400, 16'd0};
        wreg[31] <= 32'd262144;
    end else if (wr_any) begin
        wk = widx(bus_addr[11:0]);
        if (wk >= 0) case (bus_addr[1:0])
            2'd0: wreg[wk][31:24] <= bus_wdata;
            2'd1: wreg[wk][23:16] <= bus_wdata;
            2'd2: wreg[wk][15:8]  <= bus_wdata;
            default: wreg[wk][7:0] <= bus_wdata;
        endcase
    end
end

// ============================================================================ fast path
wire [7:0] fp_rx_tdata; wire fp_rx_tvalid, fp_rx_tlast, fp_rx_tuser;
wire [7:0] slow_tx_tdata; wire slow_tx_tvalid, slow_tx_tready, slow_tx_tlast, slow_tx_tuser;
wire [2:0]  fps_state, fps_reason;
wire [31:0] fps_snd_una, fps_snd_max, fps_rcv_nxt, fps_tx_frames, fps_retx, fps_fast_retx, fps_rto,
            fps_tx_busy, fps_rx_frames, fps_rx_ooo, fps_rx_bad, fps_udp_pk, fps_udp_lost, fps_udp_ooo, fps_jitter;
wire [39:0] fps_tx_payload, fps_rx_payload;
wire [31:0] local_ip;

fast_path fp (
    .core_clk(core_clk), .core_rst(rst_core),
    .cfg_enable(fp_enable), .cfg_stop(st_fp_stop), .cfg_mode(fp_mode),
    .cfg_local_mac(net_mac), .cfg_peer_mac(fp_peer_mac), .cfg_local_ip(local_ip), .cfg_peer_ip(fp_peer_ip),
    .cfg_local_port(fp_lport), .cfg_peer_port(fp_pport), .cfg_snd_nxt(fp_snd), .cfg_rcv_nxt(fp_rcv),
    .cfg_mss(fp_mss), .cfg_peer_ws(fp_peer_ws), .cfg_our_ws(fp_our_ws), .cfg_peer_wnd(fp_peer_wnd),
    .cfg_udp_len(fp_udp_len), .cfg_rate_q16(fp_rate), .cfg_win_cap(fp_win_cap), .cfg_pcount64(fp_pcount64),
    .cfg_max_ms(fp_max_ms), .cfg_udp_sec0(fp_sec0), .link_up(net_ctrl[3]),
    .st_state(fps_state), .st_stop_reason(fps_reason), .st_snd_una(fps_snd_una), .st_snd_max(fps_snd_max),
    .st_tx_payload(fps_tx_payload), .st_tx_frames(fps_tx_frames), .st_retx_segs(fps_retx),
    .st_fast_retx(fps_fast_retx), .st_rto_events(fps_rto), .st_tx_busy_cycles(fps_tx_busy),
    .st_rcv_nxt(fps_rcv_nxt), .st_rx_payload(fps_rx_payload), .st_rx_frames(fps_rx_frames),
    .st_rx_ooo(fps_rx_ooo), .st_rx_bad(fps_rx_bad), .st_udp_packets(fps_udp_pk),
    .st_udp_lost(fps_udp_lost), .st_udp_ooo(fps_udp_ooo), .st_jitter_q16(fps_jitter),
    .rx_clk(rx_clk), .rx_rst(rst_rx),
    .s_rx_tdata(mac_rx_tdata), .s_rx_tvalid(mac_rx_tvalid), .s_rx_tlast(mac_rx_tlast), .s_rx_tuser(mac_rx_tuser),
    .m_rx_tdata(fp_rx_tdata), .m_rx_tvalid(fp_rx_tvalid), .m_rx_tlast(fp_rx_tlast), .m_rx_tuser(fp_rx_tuser),
    .tx_clk(gtx_clk), .tx_rst(rst_tx),
    .s_slow_tdata(slow_tx_tdata), .s_slow_tvalid(slow_tx_tvalid), .s_slow_tlast(slow_tx_tlast),
    .s_slow_tuser(slow_tx_tuser), .s_slow_tready(slow_tx_tready),
    .m_tx_tdata(mac_tx_tdata), .m_tx_tvalid(mac_tx_tvalid), .m_tx_tlast(mac_tx_tlast),
    .m_tx_tuser(mac_tx_tuser), .m_tx_tready(mac_tx_tready)
);

// ============================================================================ MAC <-> core FIFOs
wire [7:0] rx_axis_tdata; wire rx_axis_tvalid, rx_axis_tready, rx_axis_tlast, rx_axis_tuser;
wire [7:0] tx_axis_tdata; wire tx_axis_tvalid, tx_axis_tready, tx_axis_tlast, tx_axis_tuser;

axis_async_fifo #(.DEPTH(2048), .DATA_WIDTH(8), .KEEP_ENABLE(0), .LAST_ENABLE(1), .ID_ENABLE(0),
                  .DEST_ENABLE(0), .USER_ENABLE(1), .USER_WIDTH(1), .FRAME_FIFO(1),
                  .DROP_BAD_FRAME(1), .DROP_WHEN_FULL(1)) rx_fifo (
    .s_clk(rx_clk), .s_rst(rst_rx),
    .s_axis_tdata(fp_rx_tdata), .s_axis_tkeep(1'b1), .s_axis_tvalid(fp_rx_tvalid), .s_axis_tready(),
    .s_axis_tlast(fp_rx_tlast), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(fp_rx_tuser),
    .m_clk(core_clk), .m_rst(rst_net),
    .m_axis_tdata(rx_axis_tdata), .m_axis_tkeep(), .m_axis_tvalid(rx_axis_tvalid), .m_axis_tready(rx_axis_tready),
    .m_axis_tlast(rx_axis_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(rx_axis_tuser),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(rxf_overflow),
    .s_status_bad_frame(), .s_status_good_frame(),
    .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(), .m_status_bad_frame(), .m_status_good_frame()
);

axis_async_fifo #(.DEPTH(2048), .DATA_WIDTH(8), .KEEP_ENABLE(0), .LAST_ENABLE(1), .ID_ENABLE(0),
                  .DEST_ENABLE(0), .USER_ENABLE(1), .USER_WIDTH(1), .FRAME_FIFO(1),
                  .DROP_BAD_FRAME(0), .DROP_WHEN_FULL(0)) tx_fifo (
    .s_clk(core_clk), .s_rst(rst_net),
    .s_axis_tdata(tx_axis_tdata), .s_axis_tkeep(1'b1), .s_axis_tvalid(tx_axis_tvalid), .s_axis_tready(tx_axis_tready),
    .s_axis_tlast(tx_axis_tlast), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(tx_axis_tuser),
    .m_clk(gtx_clk), .m_rst(rst_tx),
    .m_axis_tdata(slow_tx_tdata), .m_axis_tkeep(), .m_axis_tvalid(slow_tx_tvalid), .m_axis_tready(slow_tx_tready),
    .m_axis_tlast(slow_tx_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(slow_tx_tuser),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(), .s_status_good_frame(),
    .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(), .m_status_bad_frame(), .m_status_good_frame()
);

// ============================================================================ Ethernet / ARP / IPv4 / UDP
wire rx_eth_hdr_valid, rx_eth_hdr_ready; wire [47:0] rx_eth_dest_mac, rx_eth_src_mac; wire [15:0] rx_eth_type;
wire [7:0] rx_eth_tdata; wire rx_eth_tvalid, rx_eth_tready, rx_eth_tlast, rx_eth_tuser;
wire tx_eth_hdr_valid, tx_eth_hdr_ready; wire [47:0] tx_eth_dest_mac, tx_eth_src_mac; wire [15:0] tx_eth_type;
wire [7:0] tx_eth_tdata; wire tx_eth_tvalid, tx_eth_tready, tx_eth_tlast, tx_eth_tuser;

eth_axis_rx eth_rx (
    .clk(core_clk), .rst(rst_net),
    .s_axis_tdata(rx_axis_tdata), .s_axis_tvalid(rx_axis_tvalid), .s_axis_tready(rx_axis_tready),
    .s_axis_tlast(rx_axis_tlast), .s_axis_tuser(rx_axis_tuser),
    .m_eth_hdr_valid(rx_eth_hdr_valid), .m_eth_hdr_ready(rx_eth_hdr_ready),
    .m_eth_dest_mac(rx_eth_dest_mac), .m_eth_src_mac(rx_eth_src_mac), .m_eth_type(rx_eth_type),
    .m_eth_payload_axis_tdata(rx_eth_tdata), .m_eth_payload_axis_tvalid(rx_eth_tvalid),
    .m_eth_payload_axis_tready(rx_eth_tready), .m_eth_payload_axis_tlast(rx_eth_tlast),
    .m_eth_payload_axis_tuser(rx_eth_tuser),
    .busy(), .error_header_early_termination()
);
eth_axis_tx eth_tx (
    .clk(core_clk), .rst(rst_net),
    .s_eth_hdr_valid(tx_eth_hdr_valid), .s_eth_hdr_ready(tx_eth_hdr_ready),
    .s_eth_dest_mac(tx_eth_dest_mac), .s_eth_src_mac(tx_eth_src_mac), .s_eth_type(tx_eth_type),
    .s_eth_payload_axis_tdata(tx_eth_tdata), .s_eth_payload_axis_tvalid(tx_eth_tvalid),
    .s_eth_payload_axis_tready(tx_eth_tready), .s_eth_payload_axis_tlast(tx_eth_tlast),
    .s_eth_payload_axis_tuser(tx_eth_tuser),
    .m_axis_tdata(tx_axis_tdata), .m_axis_tvalid(tx_axis_tvalid), .m_axis_tready(tx_axis_tready),
    .m_axis_tlast(tx_axis_tlast), .m_axis_tuser(tx_axis_tuser),
    .busy()
);

// IP (non-UDP) and UDP channels of udp_complete
wire        rx_ip_hdr_valid, rx_ip_hdr_ready; wire [3:0] rx_ip_ihl; wire [15:0] rx_ip_length;
wire [7:0]  rx_ip_protocol; wire [31:0] rx_ip_source_ip, rx_ip_dest_ip;
wire [7:0]  rx_ip_tdata; wire rx_ip_tvalid, rx_ip_tready, rx_ip_tlast, rx_ip_tuser;
wire        tx_ip_hdr_valid, tx_ip_hdr_ready; wire [15:0] tx_ip_length; wire [7:0] tx_ip_protocol, tx_ip_ttl;
wire [31:0] tx_ip_source_ip, tx_ip_dest_ip;
wire [7:0]  tx_ip_tdata; wire tx_ip_tvalid, tx_ip_tready, tx_ip_tlast, tx_ip_tuser;
wire        rx_udp_hdr_valid, rx_udp_hdr_ready; wire [31:0] rx_udp_source_ip, rx_udp_dest_ip;
wire [15:0] rx_udp_source_port, rx_udp_dest_port, rx_udp_length;
wire [7:0]  rx_udp_tdata; wire rx_udp_tvalid, rx_udp_tready, rx_udp_tlast, rx_udp_tuser;
wire        tx_udp_hdr_valid, tx_udp_hdr_ready; wire [31:0] tx_udp_source_ip, tx_udp_dest_ip;
wire [15:0] tx_udp_source_port, tx_udp_dest_port, tx_udp_length;
wire [7:0]  tx_udp_tdata; wire tx_udp_tvalid, tx_udp_tready, tx_udp_tlast;
wire [47:0] rx_ip_eth_src, rx_udp_eth_src;
wire        ip_rx_busy, ip_tx_busy, udp_rx_busy, udp_tx_busy;
wire        ip_err_hdr, ip_err_csum, ip_err_arp;
wire [31:0] subnet_mask, gateway_ip;

udp_complete #(.ARP_CACHE_ADDR_WIDTH(3), .UDP_CHECKSUM_GEN_ENABLE(0)) udp_stack (
    .clk(core_clk), .rst(rst_net),
    .s_eth_hdr_valid(rx_eth_hdr_valid), .s_eth_hdr_ready(rx_eth_hdr_ready),
    .s_eth_dest_mac(rx_eth_dest_mac), .s_eth_src_mac(rx_eth_src_mac), .s_eth_type(rx_eth_type),
    .s_eth_payload_axis_tdata(rx_eth_tdata), .s_eth_payload_axis_tvalid(rx_eth_tvalid),
    .s_eth_payload_axis_tready(rx_eth_tready), .s_eth_payload_axis_tlast(rx_eth_tlast),
    .s_eth_payload_axis_tuser(rx_eth_tuser),
    .m_eth_hdr_valid(tx_eth_hdr_valid), .m_eth_hdr_ready(tx_eth_hdr_ready),
    .m_eth_dest_mac(tx_eth_dest_mac), .m_eth_src_mac(tx_eth_src_mac), .m_eth_type(tx_eth_type),
    .m_eth_payload_axis_tdata(tx_eth_tdata), .m_eth_payload_axis_tvalid(tx_eth_tvalid),
    .m_eth_payload_axis_tready(tx_eth_tready), .m_eth_payload_axis_tlast(tx_eth_tlast),
    .m_eth_payload_axis_tuser(tx_eth_tuser),
    .s_ip_hdr_valid(tx_ip_hdr_valid), .s_ip_hdr_ready(tx_ip_hdr_ready),
    .s_ip_dscp(6'd0), .s_ip_ecn(2'd0), .s_ip_length(tx_ip_length), .s_ip_ttl(tx_ip_ttl),
    .s_ip_protocol(tx_ip_protocol), .s_ip_source_ip(tx_ip_source_ip), .s_ip_dest_ip(tx_ip_dest_ip),
    .s_ip_payload_axis_tdata(tx_ip_tdata), .s_ip_payload_axis_tvalid(tx_ip_tvalid),
    .s_ip_payload_axis_tready(tx_ip_tready), .s_ip_payload_axis_tlast(tx_ip_tlast),
    .s_ip_payload_axis_tuser(tx_ip_tuser),
    .m_ip_hdr_valid(rx_ip_hdr_valid), .m_ip_hdr_ready(rx_ip_hdr_ready),
    .m_ip_eth_dest_mac(), .m_ip_eth_src_mac(rx_ip_eth_src), .m_ip_eth_type(), .m_ip_version(), .m_ip_ihl(rx_ip_ihl),
    .m_ip_dscp(), .m_ip_ecn(), .m_ip_length(rx_ip_length), .m_ip_identification(), .m_ip_flags(),
    .m_ip_fragment_offset(), .m_ip_ttl(), .m_ip_protocol(rx_ip_protocol), .m_ip_header_checksum(),
    .m_ip_source_ip(rx_ip_source_ip), .m_ip_dest_ip(rx_ip_dest_ip),
    .m_ip_payload_axis_tdata(rx_ip_tdata), .m_ip_payload_axis_tvalid(rx_ip_tvalid),
    .m_ip_payload_axis_tready(rx_ip_tready), .m_ip_payload_axis_tlast(rx_ip_tlast),
    .m_ip_payload_axis_tuser(rx_ip_tuser),
    .s_udp_hdr_valid(tx_udp_hdr_valid), .s_udp_hdr_ready(tx_udp_hdr_ready),
    .s_udp_ip_dscp(6'd0), .s_udp_ip_ecn(2'd0), .s_udp_ip_ttl(8'd64),
    .s_udp_ip_source_ip(tx_udp_source_ip), .s_udp_ip_dest_ip(tx_udp_dest_ip),
    .s_udp_source_port(tx_udp_source_port), .s_udp_dest_port(tx_udp_dest_port),
    .s_udp_length(tx_udp_length), .s_udp_checksum(16'd0),
    .s_udp_payload_axis_tdata(tx_udp_tdata), .s_udp_payload_axis_tvalid(tx_udp_tvalid),
    .s_udp_payload_axis_tready(tx_udp_tready), .s_udp_payload_axis_tlast(tx_udp_tlast),
    .s_udp_payload_axis_tuser(1'b0),
    .m_udp_hdr_valid(rx_udp_hdr_valid), .m_udp_hdr_ready(rx_udp_hdr_ready),
    .m_udp_eth_dest_mac(), .m_udp_eth_src_mac(rx_udp_eth_src), .m_udp_eth_type(), .m_udp_ip_version(), .m_udp_ip_ihl(),
    .m_udp_ip_dscp(), .m_udp_ip_ecn(), .m_udp_ip_length(), .m_udp_ip_identification(), .m_udp_ip_flags(),
    .m_udp_ip_fragment_offset(), .m_udp_ip_ttl(), .m_udp_ip_protocol(), .m_udp_ip_header_checksum(),
    .m_udp_ip_source_ip(rx_udp_source_ip), .m_udp_ip_dest_ip(rx_udp_dest_ip),
    .m_udp_source_port(rx_udp_source_port), .m_udp_dest_port(rx_udp_dest_port),
    .m_udp_length(rx_udp_length), .m_udp_checksum(),
    .m_udp_payload_axis_tdata(rx_udp_tdata), .m_udp_payload_axis_tvalid(rx_udp_tvalid),
    .m_udp_payload_axis_tready(rx_udp_tready), .m_udp_payload_axis_tlast(rx_udp_tlast),
    .m_udp_payload_axis_tuser(rx_udp_tuser),
    .ip_rx_busy(ip_rx_busy), .ip_tx_busy(ip_tx_busy), .udp_rx_busy(udp_rx_busy), .udp_tx_busy(udp_tx_busy),
    .ip_rx_error_header_early_termination(), .ip_rx_error_payload_early_termination(),
    .ip_rx_error_invalid_header(ip_err_hdr), .ip_rx_error_invalid_checksum(ip_err_csum),
    .ip_tx_error_payload_early_termination(), .ip_tx_error_arp_failed(ip_err_arp),
    .udp_rx_error_header_early_termination(), .udp_rx_error_payload_early_termination(),
    .udp_tx_error_payload_early_termination(),
    .local_mac(net_mac), .local_ip(local_ip), .gateway_ip(gateway_ip), .subnet_mask(subnet_mask),
    .clear_arp_cache(1'b0)
);

// ============================================================================ IP: ICMP + TCP
wire icmp_hdr_valid, icmp_hdr_ready, icmp_tvalid, icmp_tready;
wire tcp_hdr_valid, tcp_hdr_ready, tcp_tvalid, tcp_tready;
wire [23:0] ip_other;
ip_rx_demux2 ip_demux (
    .clk(core_clk), .rst(rst_net),
    .s_hdr_valid(rx_ip_hdr_valid), .s_hdr_ready(rx_ip_hdr_ready), .s_protocol(rx_ip_protocol),
    .s_length(rx_ip_length), .s_tdata(rx_ip_tdata), .s_tvalid(rx_ip_tvalid), .s_tlast(rx_ip_tlast),
    .s_tuser(rx_ip_tuser), .s_tready(rx_ip_tready),
    .a_hdr_valid(icmp_hdr_valid), .a_hdr_ready(icmp_hdr_ready), .a_tvalid(icmp_tvalid), .a_tready(icmp_tready),
    .b_hdr_valid(tcp_hdr_valid), .b_hdr_ready(tcp_hdr_ready), .b_tvalid(tcp_tvalid), .b_tready(tcp_tready),
    .cnt_other(ip_other)
);

wire icmp_m_hdr_valid, icmp_m_hdr_ready, icmp_m_tvalid, icmp_m_tready, icmp_m_tlast, icmp_m_tuser;
wire [15:0] icmp_m_length; wire [7:0] icmp_m_protocol, icmp_m_ttl, icmp_m_tdata; wire [31:0] icmp_m_src, icmp_m_dst;
wire ping_busy; wire [9:0] ping_sent, ping_received, ping_late, ping_dup, ping_overflow;
wire [5:0] ping_res_count; wire [15:0] ping_res_seq; wire [31:0] ping_res_rtt;
wire [23:0] icmp_echo_rx, icmp_echo_tx, icmp_drop_busy, icmp_drop_oversize, icmp_drop_badsum;

icmp_engine icmp (
    .clk(core_clk), .rst(rst_net), .local_ip(local_ip), .now_us(uptime_us), .ms_tick(ms_tick),
    .s_hdr_valid(icmp_hdr_valid), .s_hdr_ready(icmp_hdr_ready), .s_ihl(rx_ip_ihl), .s_length(rx_ip_length),
    .s_protocol(rx_ip_protocol), .s_source_ip(rx_ip_source_ip), .s_dest_ip(rx_ip_dest_ip),
    .s_tdata(rx_ip_tdata), .s_tvalid(icmp_tvalid), .s_tlast(rx_ip_tlast), .s_tuser(rx_ip_tuser), .s_tready(icmp_tready),
    .m_hdr_valid(icmp_m_hdr_valid), .m_hdr_ready(icmp_m_hdr_ready), .m_length(icmp_m_length),
    .m_protocol(icmp_m_protocol), .m_ttl(icmp_m_ttl), .m_source_ip(icmp_m_src), .m_dest_ip(icmp_m_dst),
    .m_tdata(icmp_m_tdata), .m_tvalid(icmp_m_tvalid), .m_tlast(icmp_m_tlast), .m_tuser(icmp_m_tuser),
    .m_tready(icmp_m_tready),
    .ping_target(ping_target), .ping_id(ping_id), .ping_size(ping_size), .ping_count(ping_count),
    .ping_interval_ms(ping_interval), .ping_timeout_us(ping_timeout), .ping_go(st_ping_go), .ping_stop(st_ping_stop),
    .ping_busy(ping_busy), .ping_sent(ping_sent), .ping_received(ping_received), .ping_late(ping_late),
    .ping_dup(ping_dup), .res_pop(st_ping_pop), .res_count(ping_res_count), .res_seq(ping_res_seq),
    .res_rtt_us(ping_res_rtt), .res_overflow(ping_overflow),
    .echo_rx(icmp_echo_rx), .echo_tx(icmp_echo_tx), .drop_busy(icmp_drop_busy),
    .drop_oversize(icmp_drop_oversize), .drop_badsum(icmp_drop_badsum)
);

wire tcp_m_hdr_valid, tcp_m_hdr_ready, tcp_m_tvalid, tcp_m_tready, tcp_m_tlast, tcp_m_tuser;
wire [15:0] tcp_m_length; wire [7:0] tcp_m_protocol, tcp_m_ttl, tcp_m_tdata; wire [31:0] tcp_m_src, tcp_m_dst;
wire [7:0]  tcp_peek;
wire        tcp_cmd_busy;
wire [31:0] tcp_state; wire [47:0] tcp_flags; wire [79:0] tcp_rx_avail; wire [87:0] tcp_tx_free;
wire [2:0]  win_slot; wire [3:0] win_state, win_peer_ws; wire [31:0] win_peer_ip, win_snd_una, win_snd_nxt, win_rcv_nxt;
wire [15:0] win_peer_port, win_local_port, win_peer_wnd, win_peer_mss; wire [7:0] win_retx; wire win_our_ws;
wire [23:0] tc_rx, tc_bad, tc_noslot, tc_ooo, tc_tx, tc_rst, tc_retx, tc_busy, tc_spdrop, tc_accept;

tcp_engine tcp (
    .clk(core_clk), .rst(rst_net), .local_ip(local_ip), .ms_tick(ms_tick),
    .http_port(http_port), .iperf_port(iperf_port), .listen_http(listen[0]), .listen_iperf(listen[1]),
    .data_expect(listen[2]), .idle_new_ms(idle_new_ms), .idle_ka_ms(idle_ka_ms),
    .rto_init_ms(rto_init_ms), .rto_max_retries(rto_max),
    .s_hdr_valid(tcp_hdr_valid), .s_hdr_ready(tcp_hdr_ready), .s_ihl(rx_ip_ihl), .s_length(rx_ip_length),
    .s_protocol(rx_ip_protocol), .s_source_ip(rx_ip_source_ip), .s_dest_ip(rx_ip_dest_ip),
    .s_tdata(rx_ip_tdata), .s_tvalid(tcp_tvalid), .s_tlast(rx_ip_tlast), .s_tuser(rx_ip_tuser), .s_tready(tcp_tready),
    .m_hdr_valid(tcp_m_hdr_valid), .m_hdr_ready(tcp_m_hdr_ready), .m_length(tcp_m_length),
    .m_protocol(tcp_m_protocol), .m_ttl(tcp_m_ttl), .m_source_ip(tcp_m_src), .m_dest_ip(tcp_m_dst),
    .m_tdata(tcp_m_tdata), .m_tvalid(tcp_m_tvalid), .m_tlast(tcp_m_tlast), .m_tuser(tcp_m_tuser), .m_tready(tcp_m_tready),
    .tx_push(bus_wr && fifo_tcp), .tx_push_slot(fifo_slot), .tx_push_data(bus_wdata),
    .tx_commit(st_tx_commit), .tx_commit_slot(bus_wdata[2:0]),
    .rx_pop(bus_pop && fifo_tcp), .rx_pop_slot(fifo_slot), .rx_peek_slot(fifo_slot), .rx_peek_data(tcp_peek),
    .cmd_valid(st_tcp_cmd), .cmd_slot(bus_wdata[5:3]), .cmd_code(bus_wdata[2:0]),
    .cmd_ip(cmd_ip), .cmd_port(cmd_port), .cmd_lport(cmd_lport),
    .fp_snd_nxt(tcp_fp_snd), .fp_rcv_nxt(tcp_fp_rcv), .cmd_busy(tcp_cmd_busy),
    .slot_state(tcp_state), .slot_flags(tcp_flags), .slot_rx_avail(tcp_rx_avail), .slot_tx_free(tcp_tx_free),
    .win_slot(win_slot), .win_state(win_state), .win_peer_ip(win_peer_ip), .win_peer_port(win_peer_port),
    .win_local_port(win_local_port), .win_snd_una(win_snd_una), .win_snd_nxt(win_snd_nxt),
    .win_rcv_nxt(win_rcv_nxt), .win_peer_wnd(win_peer_wnd), .win_peer_ws(win_peer_ws),
    .win_peer_mss(win_peer_mss), .win_retx(win_retx), .win_our_ws(win_our_ws),
    .cnt_rx_segs(tc_rx), .cnt_rx_bad(tc_bad), .cnt_rx_noslot(tc_noslot), .cnt_rx_ooo(tc_ooo),
    .cnt_tx_segs(tc_tx), .cnt_rst_tx(tc_rst), .cnt_retx(tc_retx), .cnt_busy(tc_busy),
    .cnt_sp_drop(tc_spdrop), .cnt_accept(tc_accept)
);

ip_tx_arb2 ip_arb (
    .clk(core_clk), .rst(rst_net),
    .a_hdr_valid(icmp_m_hdr_valid), .a_hdr_ready(icmp_m_hdr_ready), .a_length(icmp_m_length),
    .a_protocol(icmp_m_protocol), .a_ttl(icmp_m_ttl), .a_source_ip(icmp_m_src), .a_dest_ip(icmp_m_dst),
    .a_tdata(icmp_m_tdata), .a_tvalid(icmp_m_tvalid), .a_tlast(icmp_m_tlast), .a_tuser(icmp_m_tuser),
    .a_tready(icmp_m_tready),
    .b_hdr_valid(tcp_m_hdr_valid), .b_hdr_ready(tcp_m_hdr_ready), .b_length(tcp_m_length),
    .b_protocol(tcp_m_protocol), .b_ttl(tcp_m_ttl), .b_source_ip(tcp_m_src), .b_dest_ip(tcp_m_dst),
    .b_tdata(tcp_m_tdata), .b_tvalid(tcp_m_tvalid), .b_tlast(tcp_m_tlast), .b_tuser(tcp_m_tuser),
    .b_tready(tcp_m_tready),
    .m_hdr_valid(tx_ip_hdr_valid), .m_hdr_ready(tx_ip_hdr_ready), .m_length(tx_ip_length),
    .m_protocol(tx_ip_protocol), .m_ttl(tx_ip_ttl), .m_source_ip(tx_ip_source_ip), .m_dest_ip(tx_ip_dest_ip),
    .m_tdata(tx_ip_tdata), .m_tvalid(tx_ip_tvalid), .m_tlast(tx_ip_tlast), .m_tuser(tx_ip_tuser),
    .m_tready(tx_ip_tready)
);

// ============================================================================ UDP: DHCP + mailbox
wire dh_hdr_valid, dh_hdr_ready, dh_tvalid, dh_tready;
wire mb_hdr_valid, mb_hdr_ready, mb_tvalid, mb_tready, mbx_can_accept;
wire [23:0] udp_rx_cnt, udp_noport, udp_mbx_drop;
udp_rx_demux udp_demux (
    .clk(core_clk), .rst(rst_net), .mbx_port_a(mbx_port_a), .mbx_port_b(mbx_port_b),
    .mbx_can_accept(mbx_can_accept),
    .s_hdr_valid(rx_udp_hdr_valid), .s_hdr_ready(rx_udp_hdr_ready), .s_dest_port(rx_udp_dest_port),
    .s_length(rx_udp_length), .s_tdata(rx_udp_tdata), .s_tvalid(rx_udp_tvalid), .s_tlast(rx_udp_tlast),
    .s_tuser(rx_udp_tuser), .s_tready(rx_udp_tready),
    .d_hdr_valid(dh_hdr_valid), .d_hdr_ready(dh_hdr_ready), .d_tvalid(dh_tvalid), .d_tready(dh_tready),
    .x_hdr_valid(mb_hdr_valid), .x_hdr_ready(mb_hdr_ready), .x_tvalid(mb_tvalid), .x_tready(mb_tready),
    .cnt_rx(udp_rx_cnt), .cnt_noport(udp_noport), .cnt_mbx_drop(udp_mbx_drop)
);

wire dh_m_hdr_valid, dh_m_hdr_ready, dh_m_tvalid, dh_m_tready, dh_m_tlast;
wire [31:0] dh_m_src, dh_m_dst; wire [15:0] dh_m_sport, dh_m_dport, dh_m_len; wire [7:0] dh_m_tdata;
wire [2:0]  dhcp_state; wire [1:0] addr_source;
wire [31:0] dns_ip, ntp_ip, server_ip, lease_s, lease_left, t1_left, t2_left;
wire [23:0] dc_discover, dc_offer, dc_request, dc_ack, dc_nak, dc_bad;

dhcp_client #(.CLK_HZ(62500000), .HOSTNAME(HOSTNAME), .HOSTNAME_LEN(HOSTNAME_LEN)) dhcp (
    .clk(core_clk), .rst(rst_net), .mac(net_mac), .xid_seed({net_mac[15:0] ^ 16'h4D52, boot_count}),
    .link_up(net_ctrl[3]), .static_enable(net_ctrl[1]), .static_only(net_ctrl[2]),
    .static_ip(static_ip), .static_mask(static_mask), .static_gw(static_gw),
    .rx_hdr_valid(dh_hdr_valid), .rx_hdr_ready(dh_hdr_ready),
    .rx_source_ip(rx_udp_source_ip), .rx_dest_ip(rx_udp_dest_ip),
    .rx_source_port(rx_udp_source_port), .rx_dest_port(rx_udp_dest_port), .rx_length(rx_udp_length),
    .rx_data(rx_udp_tdata), .rx_valid(dh_tvalid), .rx_last(rx_udp_tlast), .rx_user(rx_udp_tuser),
    .rx_ready(dh_tready),
    .tx_hdr_valid(dh_m_hdr_valid), .tx_hdr_ready(dh_m_hdr_ready),
    .tx_source_ip(dh_m_src), .tx_dest_ip(dh_m_dst), .tx_source_port(dh_m_sport), .tx_dest_port(dh_m_dport),
    .tx_length(dh_m_len), .tx_data(dh_m_tdata), .tx_valid(dh_m_tvalid), .tx_last(dh_m_tlast),
    .tx_ready(dh_m_tready),
    .state(dhcp_state), .addr_source(addr_source), .local_ip(local_ip), .subnet_mask(subnet_mask),
    .gateway_ip(gateway_ip), .dns_ip(dns_ip), .ntp_ip(ntp_ip), .server_ip(server_ip),
    .lease_seconds(lease_s), .lease_left(lease_left), .t1_left(t1_left), .t2_left(t2_left),
    .discover_tx(dc_discover), .offer_rx(dc_offer), .request_tx(dc_request), .ack_rx(dc_ack),
    .nak_rx(dc_nak), .bad_rx(dc_bad)
);

wire mx_m_hdr_valid, mx_m_hdr_ready, mx_m_tvalid, mx_m_tready, mx_m_tlast;
wire [31:0] mx_m_src, mx_m_dst; wire [15:0] mx_m_sport, mx_m_dport, mx_m_len; wire [7:0] mx_m_tdata;
wire        mbx_rx_full, mbx_tx_busy; wire [31:0] mbx_rx_ip; wire [15:0] mbx_rx_pport, mbx_rx_lport, mbx_rx_len;
wire [7:0]  mbx_peek; wire [23:0] mbx_rx_bad; wire [9:0] mbx_tx_len;

udp_mailbox mbx (
    .clk(core_clk), .rst(rst_net), .local_ip(local_ip),
    .s_hdr_valid(mb_hdr_valid), .s_hdr_ready(mb_hdr_ready), .s_source_ip(rx_udp_source_ip),
    .s_source_port(rx_udp_source_port), .s_dest_port(rx_udp_dest_port), .s_length(rx_udp_length),
    .s_tdata(rx_udp_tdata), .s_tvalid(mb_tvalid), .s_tlast(rx_udp_tlast), .s_tuser(rx_udp_tuser),
    .s_tready(mb_tready), .can_accept(mbx_can_accept),
    .rx_full(mbx_rx_full), .rx_peer_ip(mbx_rx_ip), .rx_peer_port(mbx_rx_pport), .rx_local_port(mbx_rx_lport),
    .rx_len(mbx_rx_len), .rx_peek(mbx_peek), .rx_pop(bus_pop && fifo_mbx), .rx_done(st_mbx_done),
    .rx_bad(mbx_rx_bad),
    .tx_peer_ip(mbx_tx_ip), .tx_peer_port(mbx_tx_pport), .tx_local_port(mbx_tx_lport),
    .tx_push(bus_wr && fifo_mbx), .tx_push_data(bus_wdata), .tx_go(st_mbx_go),
    .tx_busy(mbx_tx_busy), .tx_len(mbx_tx_len),
    .m_hdr_valid(mx_m_hdr_valid), .m_hdr_ready(mx_m_hdr_ready), .m_source_ip(mx_m_src), .m_dest_ip(mx_m_dst),
    .m_source_port(mx_m_sport), .m_dest_port(mx_m_dport), .m_length(mx_m_len),
    .m_tdata(mx_m_tdata), .m_tvalid(mx_m_tvalid), .m_tlast(mx_m_tlast), .m_tready(mx_m_tready)
);

udp_tx_arb2 udp_arb (
    .clk(core_clk), .rst(rst_net),
    .a_hdr_valid(dh_m_hdr_valid), .a_hdr_ready(dh_m_hdr_ready), .a_source_ip(dh_m_src), .a_dest_ip(dh_m_dst),
    .a_source_port(dh_m_sport), .a_dest_port(dh_m_dport), .a_length(dh_m_len),
    .a_tdata(dh_m_tdata), .a_tvalid(dh_m_tvalid), .a_tlast(dh_m_tlast), .a_tready(dh_m_tready),
    .b_hdr_valid(mx_m_hdr_valid), .b_hdr_ready(mx_m_hdr_ready), .b_source_ip(mx_m_src), .b_dest_ip(mx_m_dst),
    .b_source_port(mx_m_sport), .b_dest_port(mx_m_dport), .b_length(mx_m_len),
    .b_tdata(mx_m_tdata), .b_tvalid(mx_m_tvalid), .b_tlast(mx_m_tlast), .b_tready(mx_m_tready),
    .m_hdr_valid(tx_udp_hdr_valid), .m_hdr_ready(tx_udp_hdr_ready), .m_source_ip(tx_udp_source_ip),
    .m_dest_ip(tx_udp_dest_ip), .m_source_port(tx_udp_source_port), .m_dest_port(tx_udp_dest_port),
    .m_length(tx_udp_length), .m_tdata(tx_udp_tdata), .m_tvalid(tx_udp_tvalid), .m_tlast(tx_udp_tlast),
    .m_tready(tx_udp_tready)
);

// ============================================================================ fast-path peer MAC
// The fast path needs the next-hop MAC of its peer, which lives only in the ARP cache of
// udp_complete (no register interface). Latch the Ethernet source of any received IP/UDP
// packet whose source IP is the configured fast-path peer; for an off-subnet peer this is
// the router, which is the correct next hop. The GD32 copies it into FP_PEER_MAC.
reg [47:0] fp_seen_mac = 0;
reg        fp_seen_valid = 0;
reg [31:0] fp_seen_for = 0;
always @(posedge core_clk) begin
    if (fp_peer_ip != fp_seen_for) begin fp_seen_valid <= 0; fp_seen_for <= fp_peer_ip; end
    else if (rx_ip_hdr_valid && rx_ip_hdr_ready && rx_ip_source_ip == fp_peer_ip && fp_peer_ip != 0) begin
        fp_seen_mac <= rx_ip_eth_src; fp_seen_valid <= 1;
    end else if (rx_udp_hdr_valid && rx_udp_hdr_ready && rx_udp_source_ip == fp_peer_ip && fp_peer_ip != 0) begin
        fp_seen_mac <= rx_udp_eth_src; fp_seen_valid <= 1;
    end
end

// ============================================================================ core counters / status
reg [23:0] cnt_arp_fail = 0, cnt_ip_bad_hdr = 0, cnt_ip_bad_csum = 0;
reg [31:0] cnt_slow_busy = 0;
reg [15:0] reset_epoch = 0;
reg        net_q = 0;
reg [47:0] snap_uptime = 0;
reg        pll_lost = 0, rx_lost = 0;
reg        ev_ping = 0, ev_dhcp = 0, ev_clock = 0;
reg [2:0]  dhcp_state_q = 0;
reg        ping_busy_q = 0;
always @(posedge core_clk) begin
    if (ip_err_arp)  cnt_arp_fail    <= cnt_arp_fail + 24'd1;
    if (ip_err_hdr)  cnt_ip_bad_hdr  <= cnt_ip_bad_hdr + 24'd1;
    if (ip_err_csum) cnt_ip_bad_csum <= cnt_ip_bad_csum + 24'd1;
    if (ip_rx_busy || ip_tx_busy || udp_rx_busy || udp_tx_busy) cnt_slow_busy <= cnt_slow_busy + 32'd1;
    net_q <= net_ctrl[0];
    if (net_ctrl[0] && !net_q) reset_epoch <= reset_epoch + 16'd1;
    if (spi_snapshot) snap_uptime <= uptime_us;
    // sticky clock faults (pll_locked low also holds rst_core, so the flag survives only
    // if the PLL relocks; it is the GD32's evidence that a relock happened)
    if (!pll_locked) pll_lost <= 1;
    if (!rx_alive)   rx_lost  <= 1;
    if (st_clk_clear) begin pll_lost <= 0; rx_lost <= 0; end
    // events
    dhcp_state_q <= dhcp_state; ping_busy_q <= ping_busy;
    if (dhcp_state != dhcp_state_q) ev_dhcp <= 1;
    if ((ping_busy_q && !ping_busy) || ping_res_count != 0) ev_ping <= 1;
    if (!pll_locked || !rx_alive) ev_clock <= 1;
    if (ev_clear) begin
        if (ev_clear_mask[2]) ev_ping <= 0;
        if (ev_clear_mask[4]) ev_dhcp <= 0;
        if (ev_clear_mask[5]) ev_clock <= 0;
    end
end
wire tcp_attention = (tcp_flags != 48'd0) || (tcp_rx_avail != 80'd0);
always @* events_q = {2'b00, ev_clock, ev_dhcp, (fps_state == 3'd3), ev_ping, mbx_rx_full, tcp_attention};

// ============================================================================ read path
function [7:0] hostname_byte;
    input [5:0] i;
    reg [8*32-1:0] sh;
    begin
        if (i >= HOSTNAME_LEN) hostname_byte = 8'h00;
        else begin sh = HOSTNAME >> (8 * (HOSTNAME_LEN - 1 - i)); hostname_byte = sh[7:0]; end
    end
endfunction

wire [23:0] rxc_frames = rxc_core[127:104];
wire [31:0] rxc_bytes  = rxc_core[103:72];
wire [23:0] rxc_fcs    = rxc_core[71:48], rxc_err = rxc_core[47:24], rxc_drop = rxc_core[23:0];
wire [23:0] txc_frames = txc_core[55:32];
wire [31:0] txc_bytes  = txc_core[31:0];

reg [31:0] rword;                                   // word at bus_addr (combinational)
reg        rpair_base;
reg [63:0] rpair_val;
integer    rs;
always @* begin
    rword = 32'd0; rpair_base = 1'b0; rpair_val = 64'd0;
    rs = bus_addr[5:3];                             // slot index for 0x0400 + 8n
    case (bus_addr[11:2])
        10'h000: rword = 32'h4D524231;              // "MRB1"
        10'h001: rword = BUILD_ID;
        10'h002: rword = BUILD_UNIX;
        10'h003: rword = {FEATURES, STATIC_LE};
        10'h004: rword = {STATIC_EBR, STATIC_PLL, reset_epoch};
        10'h005: rword = {4'd0, rx_lost, rx_alive, pll_lost, pll_locked, 24'd0};
        10'h006, 10'h007: begin rpair_base = (bus_addr[2:0] == 3'd0); rpair_val = {16'd0, uptime_us}; end
        10'h008: rword = {16'd0, snap_uptime[47:32]};
        10'h009: rword = snap_uptime[31:0];
        10'h00A: rword = {events_q, 24'd0};
        10'h040: rword = wreg[0];
        10'h041: rword = {wreg[1][31:8], 8'd14};
        10'h042, 10'h043, 10'h044, 10'h045, 10'h046, 10'h047, 10'h048, 10'h049:
            rword = {hostname_byte({bus_addr[5:2] - 4'd2, 2'd0}),     hostname_byte({bus_addr[5:2] - 4'd2, 2'd1}),
                     hostname_byte({bus_addr[5:2] - 4'd2, 2'd2}),     hostname_byte({bus_addr[5:2] - 4'd2, 2'd3})};
        10'h04A: rword = wreg[2];  10'h04B: rword = wreg[3];  10'h04C: rword = wreg[4];  10'h04D: rword = wreg[5];
        10'h050: rword = {5'd0, dhcp_state, 6'd0, addr_source, 16'd0};
        10'h051: rword = local_ip;    10'h052: rword = subnet_mask; 10'h053: rword = gateway_ip;
        10'h054: rword = dns_ip;      10'h055: rword = ntp_ip;      10'h056: rword = server_ip;
        10'h057: rword = lease_s;     10'h058: rword = t1_left;     10'h059: rword = t2_left;
        10'h05A: rword = lease_left;
        10'h05B: rword = {8'd0, dc_discover}; 10'h05C: rword = {8'd0, dc_offer}; 10'h05D: rword = {8'd0, dc_request};
        10'h05E: rword = {8'd0, dc_ack};      10'h05F: rword = {8'd0, dc_nak};   10'h060: rword = {8'd0, dc_bad};
        // ---- counters 0x0200
        10'h080: rword = {8'd0, rxc_frames};  10'h081: rword = rxc_bytes;        10'h082: rword = {8'd0, rxc_fcs};
        10'h083: rword = {8'd0, rxc_err};     10'h084: rword = {8'd0, rxc_drop}; 10'h085: rword = {8'd0, txc_frames};
        10'h086: rword = txc_bytes;           10'h087: rword = {8'd0, cnt_arp_fail};
        10'h088: rword = {8'd0, cnt_ip_bad_hdr}; 10'h089: rword = {8'd0, cnt_ip_bad_csum};
        10'h08A: rword = {8'd0, udp_rx_cnt};  10'h08B: rword = {8'd0, udp_noport};
        10'h08C: rword = {8'd0, tc_rx};       10'h08D: rword = {8'd0, tc_bad};   10'h08E: rword = {8'd0, tc_noslot};
        10'h08F: rword = {8'd0, tc_ooo};      10'h090: rword = {8'd0, tc_tx};    10'h091: rword = {8'd0, tc_rst};
        10'h092: rword = {8'd0, tc_retx};     10'h093: rword = {8'd0, tc_busy};  10'h094: rword = {8'd0, tc_spdrop};
        10'h095: rword = {8'd0, tc_accept};   10'h096: rword = cnt_slow_busy;    10'h097: rword = {spi_trans, spi_abort};
        10'h098: rword = {8'd0, ip_other};
        // ---- TCP slots 0x0400 + 8n
        10'h100, 10'h102, 10'h104, 10'h106, 10'h108, 10'h10A, 10'h10C, 10'h10E:
            rword = {4'd0, tcp_state[rs*4 +: 4], 2'd0, tcp_flags[rs*6 +: 6], 6'd0, tcp_rx_avail[rs*10 +: 10]};
        10'h101, 10'h103, 10'h105, 10'h107, 10'h109, 10'h10B, 10'h10D, 10'h10F:
            rword = {5'd0, tcp_tx_free[rs*11 +: 11], 16'd0};
        10'h110: rword = {5'd0, win_slot, 4'd0, win_state, 7'd0, win_our_ws, 4'd0, win_peer_ws};
        10'h111: rword = win_peer_ip;  10'h112: rword = {win_peer_port, win_local_port};
        10'h113: rword = win_snd_una;  10'h114: rword = win_snd_nxt;  10'h115: rword = win_rcv_nxt;
        10'h116: rword = {win_peer_wnd, win_peer_mss};                10'h117: rword = {win_retx, 24'd0};
        10'h120: rword = wreg[6];  10'h121: rword = wreg[7];  10'h122: rword = wreg[8];  10'h123: rword = wreg[9];
        10'h124: rword = {16'd0, 7'd0, tcp_cmd_busy, 8'd0};
        10'h140: rword = wreg[10]; 10'h141: rword = wreg[11]; 10'h142: rword = wreg[12]; 10'h143: rword = wreg[13];
        // ---- mailbox 0x0600
        10'h180: rword = wreg[14];
        10'h181: rword = {7'd0, mbx_rx_full, 8'd0, mbx_rx_len};
        10'h182: rword = mbx_rx_ip;    10'h183: rword = {mbx_rx_pport, mbx_rx_lport};
        10'h185: rword = wreg[15];     10'h186: rword = wreg[16];
        10'h187: rword = {8'd0, 7'd0, mbx_tx_busy, 6'd0, mbx_tx_len};
        10'h188: rword = {8'd0, mbx_rx_bad};  10'h189: rword = {8'd0, udp_mbx_drop};
        // ---- ping 0x0700
        10'h1C0: rword = wreg[17]; 10'h1C1: rword = wreg[18]; 10'h1C2: rword = wreg[19]; 10'h1C3: rword = wreg[20];
        10'h1C4: rword = {16'd0, 7'd0, ping_busy, 8'd0};
        10'h1C5: rword = {6'd0, ping_sent, 6'd0, ping_received};
        10'h1C6: rword = {6'd0, ping_late, 6'd0, ping_dup};
        10'h1C7: rword = {2'd0, ping_res_count, 8'd0, ping_res_seq};
        10'h1C8: rword = ping_res_rtt;
        10'h1CA: rword = {6'd0, ping_overflow, 16'd0};
        10'h1CB: rword = {8'd0, icmp_echo_rx};   10'h1CC: rword = {8'd0, icmp_echo_tx};
        10'h1CD: rword = {8'd0, icmp_drop_busy}; 10'h1CE: rword = {8'd0, icmp_drop_oversize};
        10'h1CF: rword = {8'd0, icmp_drop_badsum};
        // ---- fast path 0x0800
        10'h200: rword = wreg[21]; 10'h201: rword = wreg[22]; 10'h202: rword = wreg[23]; 10'h203: rword = wreg[24];
        10'h204: rword = wreg[25]; 10'h205: rword = wreg[26]; 10'h206: rword = wreg[27]; 10'h207: rword = wreg[28];
        10'h208: rword = wreg[29]; 10'h209: rword = wreg[30]; 10'h20A: rword = wreg[31]; 10'h20B: rword = wreg[32];
        10'h20C: rword = wreg[33]; 10'h20D: rword = wreg[34];
        10'h210: rword = {5'd0, fps_state, 5'd0, fps_reason, 16'd0};
        10'h211: rword = fps_snd_una;  10'h212: rword = fps_snd_max;  10'h213: rword = fps_rcv_nxt;
        10'h214, 10'h215: begin rpair_base = (bus_addr[2:0] == 3'd0); rpair_val = {24'd0, fps_tx_payload}; end
        10'h216, 10'h217: begin rpair_base = (bus_addr[2:0] == 3'd0); rpair_val = {24'd0, fps_rx_payload}; end
        10'h218: rword = fps_tx_frames; 10'h219: rword = fps_retx;    10'h21A: rword = fps_fast_retx;
        10'h21B: rword = fps_rto;       10'h21C: rword = fps_tx_busy; 10'h21D: rword = fps_rx_frames;
        10'h21E: rword = fps_rx_ooo;    10'h21F: rword = fps_rx_bad;  10'h220: rword = fps_udp_pk;
        10'h221: rword = fps_udp_lost;  10'h222: rword = fps_udp_ooo; 10'h223: rword = fps_jitter;
        10'h224: rword = {7'd0, fp_seen_valid, 8'd0, fp_seen_mac[47:32]};
        10'h225: rword = fp_seen_mac[31:0];
        default: rword = 32'd0;
    endcase
end
wire is_pair = (bus_addr[15:12] == 4'h0) &&
               ((bus_addr[11:3] == 9'h003) || (bus_addr[11:3] == 9'h10A) || (bus_addr[11:3] == 9'h10B));

// two-stage read pipeline (spi_regs_slave RD_LATENCY = 2)
reg [31:0] word_hold = 0;
reg [13:0] word_idx = 14'h3FFF;
reg [63:0] pair_hold = 0;
reg [15:0] rd_addr_q = 0;
reg        rd_q = 0;
reg        is_pair_q = 0;
always @(posedge core_clk) begin
    rd_q <= bus_rd;
    if (bus_rd) begin
        rd_addr_q <= bus_addr;
        is_pair_q <= is_pair;
        // word-atomic: latch on the first byte of a word or on a jump to another word
        if (bus_addr[1:0] == 2'd0 || bus_addr[15:2] != word_idx) begin
            word_hold <= rword; word_idx <= bus_addr[15:2];
        end
        if (is_pair && rpair_base) pair_hold <= rpair_val;
    end
    if (rd_q) begin
        if (rd_addr_q[15:12] == 4'h1)
            bus_rdata <= (rd_addr_q[11:8] == 4'h8) ? mbx_peek : tcp_peek;
        else if (is_pair_q)
            bus_rdata <= pair_hold[8 * (7 - rd_addr_q[2:0]) +: 8];
        else
            bus_rdata <= word_hold[8 * (3 - rd_addr_q[1:0]) +: 8];
    end
end

endmodule
