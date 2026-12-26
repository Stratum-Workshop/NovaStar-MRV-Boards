/*

Copyright (c) 2014-2023 Alex Forencich

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.

*/


module mrv308_ip(
 input wire clk_125mhz,
 input wire phy0_rx_clk, input wire [3:0] phy0_rxd, input wire phy0_rx_ctl,
 output wire phy0_tx_clk, output wire [3:0] phy0_txd, output wire phy0_tx_ctl,
 input wire phy1_rx_clk, input wire [3:0] phy1_rxd, input wire phy1_rx_ctl,
 output wire phy1_tx_clk, output wire [3:0] phy1_txd, output wire phy1_tx_ctl,
 input wire spi_sck,spi_mosi, inout wire spi_miso
);
wire gtx_clk,core_clk,rx0_clock,rx1_clock,pll_clk,pll_locked;
`ifdef MRV308_SIM
mrv_pll_model clock_generator(.CLKI(clk_125mhz),.CLKOP(pll_clk),.LOCK(pll_locked));
`else
pll clock_generator(.CLKI(clk_125mhz),.CLKOP(pll_clk),.LOCK(pll_locked));
`endif
xsDCC tx_clock(.CLKI(pll_clk),.CE(1'b1),.CLKO(gtx_clk));
reg core_divide=0;
always @(posedge gtx_clk)core_divide<=~core_divide;
xsDCC core_clock(.CLKI(core_divide),.CE(1'b1),.CLKO(core_clk));
xsDCC rx_clock0(.CLKI(phy0_rx_clk),.CE(1'b1),.CLKO(rx0_clock));
xsDCC rx_clock1(.CLKI(phy1_rx_clk),.CE(1'b1),.CLKO(rx1_clock));
reg [18:0] reset_counter=0;
always @(posedge core_clk)if(!pll_locked)reset_counter<=0;else if(!(&reset_counter))reset_counter<=reset_counter+1;
wire rst_125mhz=!(&reset_counter)||!pll_locked;
// AXI between MAC and Ethernet modules
wire [7:0] rx_axis_tdata;
wire rx_axis_tvalid;
wire rx_axis_tready;
wire rx_axis_tlast;
wire rx_axis_tuser;

wire [7:0] tx_axis_tdata;
wire tx_axis_tvalid;
wire tx_axis_tready;
wire tx_axis_tlast;
wire tx_axis_tuser;

// Ethernet frame between Ethernet modules and UDP stack
wire rx_eth_hdr_ready;
wire rx_eth_hdr_valid;
wire [47:0] rx_eth_dest_mac;
wire [47:0] rx_eth_src_mac;
wire [15:0] rx_eth_type;
wire [7:0] rx_eth_payload_axis_tdata;
wire rx_eth_payload_axis_tvalid;
wire rx_eth_payload_axis_tready;
wire rx_eth_payload_axis_tlast;
wire rx_eth_payload_axis_tuser;

wire tx_eth_hdr_ready;
wire tx_eth_hdr_valid;
wire [47:0] tx_eth_dest_mac;
wire [47:0] tx_eth_src_mac;
wire [15:0] tx_eth_type;
wire [7:0] tx_eth_payload_axis_tdata;
wire tx_eth_payload_axis_tvalid;
wire tx_eth_payload_axis_tready;
wire tx_eth_payload_axis_tlast;
wire tx_eth_payload_axis_tuser;

// IP frame connections
wire rx_ip_hdr_valid;
wire rx_ip_hdr_ready;
wire [47:0] rx_ip_eth_dest_mac;
wire [47:0] rx_ip_eth_src_mac;
wire [15:0] rx_ip_eth_type;
wire [3:0] rx_ip_version;
wire [3:0] rx_ip_ihl;
wire [5:0] rx_ip_dscp;
wire [1:0] rx_ip_ecn;
wire [15:0] rx_ip_length;
wire [15:0] rx_ip_identification;
wire [2:0] rx_ip_flags;
wire [12:0] rx_ip_fragment_offset;
wire [7:0] rx_ip_ttl;
wire [7:0] rx_ip_protocol;
wire [15:0] rx_ip_header_checksum;
wire [31:0] rx_ip_source_ip;
wire [31:0] rx_ip_dest_ip;
wire [7:0] rx_ip_payload_axis_tdata;
wire rx_ip_payload_axis_tvalid;
wire rx_ip_payload_axis_tready;
wire rx_ip_payload_axis_tlast;
wire rx_ip_payload_axis_tuser;

wire tx_ip_hdr_valid;
wire tx_ip_hdr_ready;
wire [5:0] tx_ip_dscp;
wire [1:0] tx_ip_ecn;
wire [15:0] tx_ip_length;
wire [7:0] tx_ip_ttl;
wire [7:0] tx_ip_protocol;
wire [31:0] tx_ip_source_ip;
wire [31:0] tx_ip_dest_ip;
wire [7:0] tx_ip_payload_axis_tdata;
wire tx_ip_payload_axis_tvalid;
wire tx_ip_payload_axis_tready;
wire tx_ip_payload_axis_tlast;
wire tx_ip_payload_axis_tuser;

// UDP frame connections
wire rx_udp_hdr_valid;
wire rx_udp_hdr_ready;
wire [47:0] rx_udp_eth_dest_mac;
wire [47:0] rx_udp_eth_src_mac;
wire [15:0] rx_udp_eth_type;
wire [3:0] rx_udp_ip_version;
wire [3:0] rx_udp_ip_ihl;
wire [5:0] rx_udp_ip_dscp;
wire [1:0] rx_udp_ip_ecn;
wire [15:0] rx_udp_ip_length;
wire [15:0] rx_udp_ip_identification;
wire [2:0] rx_udp_ip_flags;
wire [12:0] rx_udp_ip_fragment_offset;
wire [7:0] rx_udp_ip_ttl;
wire [7:0] rx_udp_ip_protocol;
wire [15:0] rx_udp_ip_header_checksum;
wire [31:0] rx_udp_ip_source_ip;
wire [31:0] rx_udp_ip_dest_ip;
wire [15:0] rx_udp_source_port;
wire [15:0] rx_udp_dest_port;
wire [15:0] rx_udp_length;
wire [15:0] rx_udp_checksum;
wire [7:0] rx_udp_payload_axis_tdata;
wire rx_udp_payload_axis_tvalid;
wire rx_udp_payload_axis_tready;
wire rx_udp_payload_axis_tlast;
wire rx_udp_payload_axis_tuser;

wire tx_udp_hdr_valid;
wire tx_udp_hdr_ready;
wire [5:0] tx_udp_ip_dscp;
wire [1:0] tx_udp_ip_ecn;
wire [7:0] tx_udp_ip_ttl;
wire [31:0] tx_udp_ip_source_ip;
wire [31:0] tx_udp_ip_dest_ip;
wire [15:0] tx_udp_source_port;
wire [15:0] tx_udp_dest_port;
wire [15:0] tx_udp_length;
wire [15:0] tx_udp_checksum;
wire [7:0] tx_udp_payload_axis_tdata;
wire tx_udp_payload_axis_tvalid;
wire tx_udp_payload_axis_tready;
wire tx_udp_payload_axis_tlast;
wire tx_udp_payload_axis_tuser;

wire [7:0] rx_fifo_udp_payload_axis_tdata;
wire rx_fifo_udp_payload_axis_tvalid;
wire rx_fifo_udp_payload_axis_tready;
wire rx_fifo_udp_payload_axis_tlast;
wire rx_fifo_udp_payload_axis_tuser;

wire [7:0] tx_fifo_udp_payload_axis_tdata;
wire tx_fifo_udp_payload_axis_tvalid;
wire tx_fifo_udp_payload_axis_tready;
wire tx_fifo_udp_payload_axis_tlast;
wire tx_fifo_udp_payload_axis_tuser;

wire [47:0] local_mac=48'h024d52560308;
wire [31:0] local_ip,gateway_ip,subnet_mask,server_ip,lease_seconds;
wire bound,rx_port;wire [1:0] dhcp_state;
wire [31:0] discovers,offers,acks,echo_rx,echo_tx;
wire arp_error;
// IP ports not used
assign rx_ip_hdr_ready = 1;
assign rx_ip_payload_axis_tready = 1;

assign tx_ip_hdr_valid = 0;
assign tx_ip_dscp = 0;
assign tx_ip_ecn = 0;
assign tx_ip_length = 0;
assign tx_ip_ttl = 0;
assign tx_ip_protocol = 0;
assign tx_ip_source_ip = 0;
assign tx_ip_dest_ip = 0;
assign tx_ip_payload_axis_tdata = 0;
assign tx_ip_payload_axis_tvalid = 0;
assign tx_ip_payload_axis_tlast = 0;
assign tx_ip_payload_axis_tuser = 0;

dhcp_endpoint #(.CLK_HZ(62500000)) client(
 .clk(core_clk),.rst(rst_125mhz),
 .rx_hdr_valid(rx_udp_hdr_valid),.rx_hdr_ready(rx_udp_hdr_ready),
 .rx_source_ip(rx_udp_ip_source_ip),.rx_dest_ip(rx_udp_ip_dest_ip),
 .rx_source_port(rx_udp_source_port),.rx_dest_port(rx_udp_dest_port),.rx_length(rx_udp_length),
 .rx_data(rx_udp_payload_axis_tdata),.rx_valid(rx_udp_payload_axis_tvalid),
 .rx_ready(rx_udp_payload_axis_tready),.rx_last(rx_udp_payload_axis_tlast),.rx_user(rx_udp_payload_axis_tuser),
 .tx_hdr_valid(tx_udp_hdr_valid),.tx_hdr_ready(tx_udp_hdr_ready),
 .tx_source_ip(tx_udp_ip_source_ip),.tx_dest_ip(tx_udp_ip_dest_ip),
 .tx_source_port(tx_udp_source_port),.tx_dest_port(tx_udp_dest_port),.tx_length(tx_udp_length),
 .tx_data(tx_udp_payload_axis_tdata),.tx_valid(tx_udp_payload_axis_tvalid),
 .tx_ready(tx_udp_payload_axis_tready),.tx_last(tx_udp_payload_axis_tlast),
 .bound(bound),.local_ip(local_ip),.subnet_mask(subnet_mask),.gateway_ip(gateway_ip),
 .server_ip(server_ip),.lease_seconds(lease_seconds),.rx_port(rx_port),.dhcp_state(dhcp_state),
 .discover_count(discovers),.offer_count(offers),.ack_count(acks),.echo_rx_count(echo_rx),.echo_tx_count(echo_tx)
);
assign tx_udp_ip_dscp=0;assign tx_udp_ip_ecn=0;assign tx_udp_ip_ttl=64;
assign tx_udp_checksum=0;assign tx_udp_payload_axis_tuser=0;
wire [7:0] gmii_tx_data;wire gmii_tx_en,gmii_tx_er;
wire [7:0] rxd0,rxd1;wire [1:0] rxc0,rxc1;
wire [7:0] axd0,axd1;wire av0,av1,al0,al1,au0,au1,ar0,ar1;
wire gf0,gf1,bf0,bf1,tf;
wire reset_rx0,reset_rx1,reset_tx;
sync_reset #(.N(4)) sr_tx(.clk(gtx_clk),.rst(rst_125mhz),.out(reset_tx));
sync_reset #(.N(4)) sr0(.clk(rx0_clock),.rst(rst_125mhz),.out(reset_rx0));
sync_reset #(.N(4)) sr1(.clk(rx1_clock),.rst(rst_125mhz),.out(reset_rx1));
genvar k;
generate for(k=0;k<4;k=k+1)begin:rio
 xsIDDRX1 i0(.D(phy0_rxd[k]),.SCLK(rx0_clock),.RST(reset_rx0),.Q0(rxd0[k]),.Q1(rxd0[k+4]));
 xsIDDRX1 i1(.D(phy1_rxd[k]),.SCLK(rx1_clock),.RST(reset_rx1),.Q0(rxd1[k]),.Q1(rxd1[k+4]));
 xsODDR o0(.D0(gmii_tx_data[k]),.D1(gmii_tx_data[k+4]),.SCLK(gtx_clk),.RST(reset_tx),.Q(phy0_txd[k]));
 xsODDR o1(.D0(gmii_tx_data[k]),.D1(gmii_tx_data[k+4]),.SCLK(gtx_clk),.RST(reset_tx),.Q(phy1_txd[k]));
end endgenerate
xsIDDRX1 ic0(.D(phy0_rx_ctl),.SCLK(rx0_clock),.RST(reset_rx0),.Q0(rxc0[0]),.Q1(rxc0[1]));
xsIDDRX1 ic1(.D(phy1_rx_ctl),.SCLK(rx1_clock),.RST(reset_rx1),.Q0(rxc1[0]),.Q1(rxc1[1]));
xsODDR oc0(.D0(gmii_tx_en),.D1(gmii_tx_en^gmii_tx_er),.SCLK(gtx_clk),.RST(reset_tx),.Q(phy0_tx_ctl));
xsODDR oc1(.D0(gmii_tx_en),.D1(gmii_tx_en^gmii_tx_er),.SCLK(gtx_clk),.RST(reset_tx),.Q(phy1_tx_ctl));
xsODDR clk0(.D0(1'b1),.D1(1'b0),.SCLK(gtx_clk),.RST(1'b0),.Q(phy0_tx_clk));
xsODDR clk1(.D0(1'b1),.D1(1'b0),.SCLK(gtx_clk),.RST(1'b0),.Q(phy1_tx_clk));
assign rx_axis_tdata=rx_port ? axd1:axd0;
assign rx_axis_tvalid=rx_port ? av1:av0;
assign rx_axis_tlast=rx_port ? al1:al0;
assign rx_axis_tuser=rx_port ? au1:au0;
assign ar0=rx_port ? 1'b1:rx_axis_tready;
assign ar1=rx_port ? rx_axis_tready:1'b1;
eth_mac_1g_fifo #(.TX_FIFO_DEPTH(1024),.RX_FIFO_DEPTH(1024),.RX_FRAME_FIFO(1),.TX_FRAME_FIFO(1)) mac0(
 .rx_clk(rx0_clock),.rx_rst(reset_rx0),.tx_clk(gtx_clk),.tx_rst(reset_tx),
 .logic_clk(core_clk),.logic_rst(rst_125mhz),
 .tx_axis_tdata(tx_axis_tdata),.tx_axis_tkeep(1'b1),
 .tx_axis_tvalid(tx_axis_tvalid),.tx_axis_tready(tx_axis_tready),
 .tx_axis_tlast(tx_axis_tlast),.tx_axis_tuser(1'b0),
 .rx_axis_tdata(axd0),.rx_axis_tvalid(av0),.rx_axis_tready(ar0),.rx_axis_tlast(al0),.rx_axis_tuser(au0),
 .gmii_rxd(rxd0),.gmii_rx_dv(rxc0[0]),.gmii_rx_er(rxc0[0]^rxc0[1]),
 .gmii_txd(gmii_tx_data),.gmii_tx_en(gmii_tx_en),.gmii_tx_er(gmii_tx_er),
 .rx_clk_enable(1'b1),.tx_clk_enable(1'b1),.rx_mii_select(1'b0),.tx_mii_select(1'b0),
 .rx_fifo_good_frame(gf0),.rx_error_bad_fcs(bf0),.tx_fifo_good_frame(tf),
 .cfg_ifg(8'd12),.cfg_tx_enable(1'b1),.cfg_rx_enable(1'b1)
);
eth_mac_1g_fifo #(.TX_FIFO_DEPTH(1024),.RX_FIFO_DEPTH(1024),.RX_FRAME_FIFO(1),.TX_FRAME_FIFO(1)) mac1(
 .rx_clk(rx1_clock),.rx_rst(reset_rx1),.tx_clk(gtx_clk),.tx_rst(reset_tx),
 .logic_clk(core_clk),.logic_rst(rst_125mhz),
 .tx_axis_tdata(8'd0),.tx_axis_tkeep(1'b1),
 .tx_axis_tvalid(1'b0),.tx_axis_tready(),
 .tx_axis_tlast(1'b0),.tx_axis_tuser(1'b0),
 .rx_axis_tdata(axd1),.rx_axis_tvalid(av1),.rx_axis_tready(ar1),.rx_axis_tlast(al1),.rx_axis_tuser(au1),
 .gmii_rxd(rxd1),.gmii_rx_dv(rxc1[0]),.gmii_rx_er(rxc1[0]^rxc1[1]),
 .gmii_txd(),.gmii_tx_en(),.gmii_tx_er(),
 .rx_clk_enable(1'b1),.tx_clk_enable(1'b1),.rx_mii_select(1'b0),.tx_mii_select(1'b0),
 .rx_fifo_good_frame(gf1),.rx_error_bad_fcs(bf1),.tx_fifo_good_frame(),
 .cfg_ifg(8'd12),.cfg_tx_enable(1'b1),.cfg_rx_enable(1'b1)
);
eth_axis_rx
eth_axis_rx_inst (
    .clk(core_clk),
    .rst(rst_125mhz),
    // AXI input
    .s_axis_tdata(rx_axis_tdata),
    .s_axis_tvalid(rx_axis_tvalid),
    .s_axis_tready(rx_axis_tready),
    .s_axis_tlast(rx_axis_tlast),
    .s_axis_tuser(rx_axis_tuser),
    // Ethernet frame output
    .m_eth_hdr_valid(rx_eth_hdr_valid),
    .m_eth_hdr_ready(rx_eth_hdr_ready),
    .m_eth_dest_mac(rx_eth_dest_mac),
    .m_eth_src_mac(rx_eth_src_mac),
    .m_eth_type(rx_eth_type),
    .m_eth_payload_axis_tdata(rx_eth_payload_axis_tdata),
    .m_eth_payload_axis_tvalid(rx_eth_payload_axis_tvalid),
    .m_eth_payload_axis_tready(rx_eth_payload_axis_tready),
    .m_eth_payload_axis_tlast(rx_eth_payload_axis_tlast),
    .m_eth_payload_axis_tuser(rx_eth_payload_axis_tuser),
    // Status signals
    .busy(),
    .error_header_early_termination()
);

eth_axis_tx
eth_axis_tx_inst (
    .clk(core_clk),
    .rst(rst_125mhz),
    // Ethernet frame input
    .s_eth_hdr_valid(tx_eth_hdr_valid),
    .s_eth_hdr_ready(tx_eth_hdr_ready),
    .s_eth_dest_mac(tx_eth_dest_mac),
    .s_eth_src_mac(tx_eth_src_mac),
    .s_eth_type(tx_eth_type),
    .s_eth_payload_axis_tdata(tx_eth_payload_axis_tdata),
    .s_eth_payload_axis_tvalid(tx_eth_payload_axis_tvalid),
    .s_eth_payload_axis_tready(tx_eth_payload_axis_tready),
    .s_eth_payload_axis_tlast(tx_eth_payload_axis_tlast),
    .s_eth_payload_axis_tuser(tx_eth_payload_axis_tuser),
    // AXI output
    .m_axis_tdata(tx_axis_tdata),
    .m_axis_tvalid(tx_axis_tvalid),
    .m_axis_tready(tx_axis_tready),
    .m_axis_tlast(tx_axis_tlast),
    .m_axis_tuser(tx_axis_tuser),
    // Status signals
    .busy()
);

udp_complete #(.ARP_CACHE_ADDR_WIDTH(3), .UDP_CHECKSUM_GEN_ENABLE(0))
udp_complete_inst (
    .clk(core_clk),
    .rst(rst_125mhz),
    // Ethernet frame input
    .s_eth_hdr_valid(rx_eth_hdr_valid),
    .s_eth_hdr_ready(rx_eth_hdr_ready),
    .s_eth_dest_mac(rx_eth_dest_mac),
    .s_eth_src_mac(rx_eth_src_mac),
    .s_eth_type(rx_eth_type),
    .s_eth_payload_axis_tdata(rx_eth_payload_axis_tdata),
    .s_eth_payload_axis_tvalid(rx_eth_payload_axis_tvalid),
    .s_eth_payload_axis_tready(rx_eth_payload_axis_tready),
    .s_eth_payload_axis_tlast(rx_eth_payload_axis_tlast),
    .s_eth_payload_axis_tuser(rx_eth_payload_axis_tuser),
    // Ethernet frame output
    .m_eth_hdr_valid(tx_eth_hdr_valid),
    .m_eth_hdr_ready(tx_eth_hdr_ready),
    .m_eth_dest_mac(tx_eth_dest_mac),
    .m_eth_src_mac(tx_eth_src_mac),
    .m_eth_type(tx_eth_type),
    .m_eth_payload_axis_tdata(tx_eth_payload_axis_tdata),
    .m_eth_payload_axis_tvalid(tx_eth_payload_axis_tvalid),
    .m_eth_payload_axis_tready(tx_eth_payload_axis_tready),
    .m_eth_payload_axis_tlast(tx_eth_payload_axis_tlast),
    .m_eth_payload_axis_tuser(tx_eth_payload_axis_tuser),
    // IP frame input
    .s_ip_hdr_valid(tx_ip_hdr_valid),
    .s_ip_hdr_ready(tx_ip_hdr_ready),
    .s_ip_dscp(tx_ip_dscp),
    .s_ip_ecn(tx_ip_ecn),
    .s_ip_length(tx_ip_length),
    .s_ip_ttl(tx_ip_ttl),
    .s_ip_protocol(tx_ip_protocol),
    .s_ip_source_ip(tx_ip_source_ip),
    .s_ip_dest_ip(tx_ip_dest_ip),
    .s_ip_payload_axis_tdata(tx_ip_payload_axis_tdata),
    .s_ip_payload_axis_tvalid(tx_ip_payload_axis_tvalid),
    .s_ip_payload_axis_tready(tx_ip_payload_axis_tready),
    .s_ip_payload_axis_tlast(tx_ip_payload_axis_tlast),
    .s_ip_payload_axis_tuser(tx_ip_payload_axis_tuser),
    // IP frame output
    .m_ip_hdr_valid(rx_ip_hdr_valid),
    .m_ip_hdr_ready(rx_ip_hdr_ready),
    .m_ip_eth_dest_mac(rx_ip_eth_dest_mac),
    .m_ip_eth_src_mac(rx_ip_eth_src_mac),
    .m_ip_eth_type(rx_ip_eth_type),
    .m_ip_version(rx_ip_version),
    .m_ip_ihl(rx_ip_ihl),
    .m_ip_dscp(rx_ip_dscp),
    .m_ip_ecn(rx_ip_ecn),
    .m_ip_length(rx_ip_length),
    .m_ip_identification(rx_ip_identification),
    .m_ip_flags(rx_ip_flags),
    .m_ip_fragment_offset(rx_ip_fragment_offset),
    .m_ip_ttl(rx_ip_ttl),
    .m_ip_protocol(rx_ip_protocol),
    .m_ip_header_checksum(rx_ip_header_checksum),
    .m_ip_source_ip(rx_ip_source_ip),
    .m_ip_dest_ip(rx_ip_dest_ip),
    .m_ip_payload_axis_tdata(rx_ip_payload_axis_tdata),
    .m_ip_payload_axis_tvalid(rx_ip_payload_axis_tvalid),
    .m_ip_payload_axis_tready(rx_ip_payload_axis_tready),
    .m_ip_payload_axis_tlast(rx_ip_payload_axis_tlast),
    .m_ip_payload_axis_tuser(rx_ip_payload_axis_tuser),
    // UDP frame input
    .s_udp_hdr_valid(tx_udp_hdr_valid),
    .s_udp_hdr_ready(tx_udp_hdr_ready),
    .s_udp_ip_dscp(tx_udp_ip_dscp),
    .s_udp_ip_ecn(tx_udp_ip_ecn),
    .s_udp_ip_ttl(tx_udp_ip_ttl),
    .s_udp_ip_source_ip(tx_udp_ip_source_ip),
    .s_udp_ip_dest_ip(tx_udp_ip_dest_ip),
    .s_udp_source_port(tx_udp_source_port),
    .s_udp_dest_port(tx_udp_dest_port),
    .s_udp_length(tx_udp_length),
    .s_udp_checksum(tx_udp_checksum),
    .s_udp_payload_axis_tdata(tx_udp_payload_axis_tdata),
    .s_udp_payload_axis_tvalid(tx_udp_payload_axis_tvalid),
    .s_udp_payload_axis_tready(tx_udp_payload_axis_tready),
    .s_udp_payload_axis_tlast(tx_udp_payload_axis_tlast),
    .s_udp_payload_axis_tuser(tx_udp_payload_axis_tuser),
    // UDP frame output
    .m_udp_hdr_valid(rx_udp_hdr_valid),
    .m_udp_hdr_ready(rx_udp_hdr_ready),
    .m_udp_eth_dest_mac(rx_udp_eth_dest_mac),
    .m_udp_eth_src_mac(rx_udp_eth_src_mac),
    .m_udp_eth_type(rx_udp_eth_type),
    .m_udp_ip_version(rx_udp_ip_version),
    .m_udp_ip_ihl(rx_udp_ip_ihl),
    .m_udp_ip_dscp(rx_udp_ip_dscp),
    .m_udp_ip_ecn(rx_udp_ip_ecn),
    .m_udp_ip_length(rx_udp_ip_length),
    .m_udp_ip_identification(rx_udp_ip_identification),
    .m_udp_ip_flags(rx_udp_ip_flags),
    .m_udp_ip_fragment_offset(rx_udp_ip_fragment_offset),
    .m_udp_ip_ttl(rx_udp_ip_ttl),
    .m_udp_ip_protocol(rx_udp_ip_protocol),
    .m_udp_ip_header_checksum(rx_udp_ip_header_checksum),
    .m_udp_ip_source_ip(rx_udp_ip_source_ip),
    .m_udp_ip_dest_ip(rx_udp_ip_dest_ip),
    .m_udp_source_port(rx_udp_source_port),
    .m_udp_dest_port(rx_udp_dest_port),
    .m_udp_length(rx_udp_length),
    .m_udp_checksum(rx_udp_checksum),
    .m_udp_payload_axis_tdata(rx_udp_payload_axis_tdata),
    .m_udp_payload_axis_tvalid(rx_udp_payload_axis_tvalid),
    .m_udp_payload_axis_tready(rx_udp_payload_axis_tready),
    .m_udp_payload_axis_tlast(rx_udp_payload_axis_tlast),
    .m_udp_payload_axis_tuser(rx_udp_payload_axis_tuser),
    // Status signals
    .ip_rx_busy(),
    .ip_tx_busy(),
    .udp_rx_busy(),
    .udp_tx_busy(),
    .ip_rx_error_header_early_termination(),
    .ip_rx_error_payload_early_termination(),
    .ip_rx_error_invalid_header(),
    .ip_rx_error_invalid_checksum(),
    .ip_tx_error_payload_early_termination(),
    .ip_tx_error_arp_failed(arp_error),
    .udp_rx_error_header_early_termination(),
    .udp_rx_error_payload_early_termination(),
    .udp_tx_error_payload_early_termination(),
    // Configuration
    .local_mac(local_mac),
    .local_ip(local_ip),
    .gateway_ip(gateway_ip),
    .subnet_mask(subnet_mask),
    .clear_arp_cache(0)
);

reg [31:0] frames0=0,frames1=0,txframes=0,fcs0=0,fcs1=0,arpfails=0,uptime=0;
reg [26:0] uptime_div=0;
always @(posedge core_clk)begin
 if(rst_125mhz)begin frames0<=0;frames1<=0;txframes<=0;fcs0<=0;fcs1<=0;arpfails<=0;uptime<=0;uptime_div<=0;end
 else begin
  if(gf0)frames0<=frames0+1;if(gf1)frames1<=frames1+1;if(tf)txframes<=txframes+1;
  if(bf0)fcs0<=fcs0+1;if(bf1)fcs1<=fcs1+1;if(arp_error)arpfails<=arpfails+1;
  if(uptime_div==62499999)begin uptime_div<=0;uptime<=uptime+1;end else uptime_div<=uptime_div+1;
 end
end
wire [767:0] status_packet={32'h4d525633,{7'd0,bound},{7'd0,rx_port},{6'd0,dhcp_state},8'd0,
 local_mac,16'd0,local_ip,subnet_mask,gateway_ip,server_ip,lease_seconds,
 discovers,offers,acks,echo_rx,echo_tx,frames0,frames1,txframes,fcs0,fcs1,arpfails,uptime,96'd0};
reg capture_freeze=0;
reg [1:0] spi_mode=0;
reg [9:0] spi_index=0;
wire [8:0] capture_read_addr=spi_index-10'd15;
wire [7:0] capture_rx_q,capture_tx_q;
wire [9:0] capture_rx_len,capture_tx_len;
wire [31:0] capture_rx_frames,capture_tx_frames;
reg tx_capture_valid_d=0;
always @(posedge gtx_clk)tx_capture_valid_d<=gmii_tx_en;
packet_capture capture_rx(.clk(core_clk),.rst(rst_125mhz),.data(axd0),.valid(av0&&ar0),.last(av0&&ar0&&al0),
 .freeze(capture_freeze),.read_clk(core_clk),.read_addr(capture_read_addr),.read_data(capture_rx_q),.length(capture_rx_len),.frames(capture_rx_frames));
packet_capture capture_tx(.clk(gtx_clk),.rst(reset_tx),.data(gmii_tx_data),.valid(gmii_tx_en),.last(tx_capture_valid_d&&!gmii_tx_en),
 .freeze(capture_tx_frames!=0),.read_clk(core_clk),.read_addr(capture_read_addr),.read_data(capture_tx_q),.length(capture_tx_len),.frames(capture_tx_frames));
function [7:0] capture_header;
 input [9:0] n;input tx;input [9:0] len;input [31:0] count;
 begin
  case(n)
   0:capture_header="M";1:capture_header=tx?"T":"R";2:capture_header="C";3:capture_header="4";
   4:capture_header={6'd0,len[9:8]};5:capture_header=len[7:0];
   6:capture_header=tx?1:capture_freeze;7:capture_header=0;
   8:capture_header=count[31:24];9:capture_header=count[23:16];10:capture_header=count[15:8];11:capture_header=count[7:0];
   default:capture_header=0;
  endcase
 end
endfunction
wire [7:0] capture_next=spi_index<15 ? capture_header(spi_index+1,spi_mode==2,spi_mode==2?capture_tx_len:capture_rx_len,spi_mode==2?capture_tx_frames:capture_rx_frames) : spi_mode==2?capture_tx_q:capture_rx_q;
reg [2:0] sck_sync=0,mosi_sync=0;
reg [15:0] spi_gap=0;
reg [2:0] inbits=0,outbits=0;
reg [7:0] spi_in=0,spi_out=0;
reg spi_active=0,start_response=0;
reg [767:0] snapshot=0;
wire spi_rise=sck_sync[2:1]==2'b01;
wire spi_fall=sck_sync[2:1]==2'b10;
assign spi_miso=spi_active ? spi_out[7]:1'bz;
always @(posedge core_clk)begin
 sck_sync<={sck_sync[1:0],spi_sck};mosi_sync<={mosi_sync[1:0],spi_mosi};
 if(rst_125mhz)capture_freeze<=0;
 if(!sck_sync[1])begin if(spi_gap!=65535)spi_gap<=spi_gap+1;end else spi_gap<=0;
 if(rst_125mhz || (spi_gap>12500 && !sck_sync[1]))begin spi_active<=0;start_response<=0;inbits<=0;outbits<=0;end
 else begin
  if(spi_rise && !spi_active)begin
   spi_in<={spi_in[6:0],mosi_sync[2]};inbits<=inbits+1;
   if(inbits==7)begin
    case({spi_in[6:0],mosi_sync[2]})
     8'ha5:begin snapshot<=status_packet;spi_mode<=0;start_response<=1;end
     8'ha6:begin spi_mode<=1;start_response<=1;end
     8'ha7:begin spi_mode<=2;start_response<=1;end
     8'ha8:capture_freeze<=1;
     8'ha9:capture_freeze<=0;
    endcase
   end
  end
  if(spi_fall)begin
   if(start_response)begin spi_out<=spi_mode==0?snapshot[767:760]:8'h4d;spi_index<=0;spi_active<=1;start_response<=0;outbits<=0;end
   else if(spi_active)begin
    outbits<=outbits+1;
    if(outbits==7)begin snapshot<={snapshot[759:0],8'd0};spi_out<=spi_mode==0?snapshot[759:752]:capture_next;spi_index<=spi_index+1;end
    else spi_out<={spi_out[6:0],1'b0};
   end
  end
 end
end
endmodule
