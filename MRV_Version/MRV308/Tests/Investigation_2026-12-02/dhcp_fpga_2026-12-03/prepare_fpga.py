from pathlib import Path
import re,shutil
b=Path(__file__).parent
repo=b/'verilog-ethernet-master';axis=b/'verilog-axis-master'
rtl=b/'rtl';rtl.mkdir(exist_ok=True)
original=(repo/'example/RV901T/fpga/rtl/fpga_core.v').read_text()
license=original[:original.index('// Language:')]
declarations=original[original.index('// AXI between MAC'):original.index('// Configuration')]
unused_ip=original[original.index('// IP ports not used'):original.index('// Loop back UDP')]
stack=original[original.index('eth_axis_rx\n'):original.index('axis_fifo #(')]
stack=stack.replace('udp_complete\nudp_complete_inst', 'udp_complete #(.ARP_CACHE_ADDR_WIDTH(3), .UDP_CHECKSUM_GEN_ENABLE(0))\nudp_complete_inst')
stack=stack.replace('.ip_tx_error_arp_failed()', '.ip_tx_error_arp_failed(arp_error)')
ports='''module mrv308_ip(
 input wire clk_125mhz,
 input wire phy0_rx_clk, input wire [3:0] phy0_rxd, input wire phy0_rx_ctl,
 output wire phy0_tx_clk, output wire [3:0] phy0_txd, output wire phy0_tx_ctl,
 input wire phy1_rx_clk, input wire [3:0] phy1_rxd, input wire phy1_rx_ctl,
 output wire phy1_tx_clk, output wire [3:0] phy1_txd, output wire phy1_tx_ctl,
 input wire spi_sck,spi_mosi, inout wire spi_miso
);
reg [18:0] reset_counter=0;
always @(posedge clk_125mhz)if(!(&reset_counter))reset_counter<=reset_counter+1;
wire rst_125mhz=!(&reset_counter);
'''
config='''wire [47:0] local_mac=48'h024d52560308;
wire [31:0] local_ip,gateway_ip,subnet_mask,server_ip,lease_seconds;
wire bound,rx_port;wire [1:0] dhcp_state;
wire [31:0] discovers,offers,acks,echo_rx,echo_tx;
wire arp_error;
'''
endpoint='''dhcp_endpoint client(
 .clk(clk_125mhz),.rst(rst_125mhz),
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
'''
mac='''wire [7:0] gmii_tx_data;wire gmii_tx_en,gmii_tx_er;
wire [7:0] rxd0,rxd1;wire [1:0] rxc0,rxc1;
wire [7:0] axd0,axd1;wire av0,av1,al0,al1,au0,au1,ar0,ar1;
wire gf0,gf1,bf0,bf1,tf;
wire reset_rx0,reset_rx1;
sync_reset #(.N(4)) sr0(.clk(phy0_rx_clk),.rst(rst_125mhz),.out(reset_rx0));
sync_reset #(.N(4)) sr1(.clk(phy1_rx_clk),.rst(rst_125mhz),.out(reset_rx1));
genvar k;
generate for(k=0;k<4;k=k+1)begin:rio
 xsIDDRX1 i0(.D(phy0_rxd[k]),.SCLK(phy0_rx_clk),.RST(reset_rx0),.Q0(rxd0[k]),.Q1(rxd0[k+4]));
 xsIDDRX1 i1(.D(phy1_rxd[k]),.SCLK(phy1_rx_clk),.RST(reset_rx1),.Q0(rxd1[k]),.Q1(rxd1[k+4]));
 xsODDR o0(.D0(gmii_tx_data[k]),.D1(gmii_tx_data[k+4]),.SCLK(clk_125mhz),.RST(rst_125mhz),.Q(phy0_txd[k]));
 xsODDR o1(.D0(gmii_tx_data[k]),.D1(gmii_tx_data[k+4]),.SCLK(clk_125mhz),.RST(rst_125mhz),.Q(phy1_txd[k]));
end endgenerate
xsIDDRX1 ic0(.D(phy0_rx_ctl),.SCLK(phy0_rx_clk),.RST(reset_rx0),.Q0(rxc0[0]),.Q1(rxc0[1]));
xsIDDRX1 ic1(.D(phy1_rx_ctl),.SCLK(phy1_rx_clk),.RST(reset_rx1),.Q0(rxc1[0]),.Q1(rxc1[1]));
xsODDR oc0(.D0(gmii_tx_en),.D1(gmii_tx_en^gmii_tx_er),.SCLK(clk_125mhz),.RST(rst_125mhz),.Q(phy0_tx_ctl));
xsODDR oc1(.D0(gmii_tx_en),.D1(gmii_tx_en^gmii_tx_er),.SCLK(clk_125mhz),.RST(rst_125mhz),.Q(phy1_tx_ctl));
xsODDR clk0(.D0(1'b1),.D1(1'b0),.SCLK(clk_125mhz),.RST(1'b0),.Q(phy0_tx_clk));
xsODDR clk1(.D0(1'b1),.D1(1'b0),.SCLK(clk_125mhz),.RST(1'b0),.Q(phy1_tx_clk));
assign rx_axis_tdata=rx_port ? axd1:axd0;
assign rx_axis_tvalid=rx_port ? av1:av0;
assign rx_axis_tlast=rx_port ? al1:al0;
assign rx_axis_tuser=rx_port ? au1:au0;
assign ar0=rx_port ? 1'b1:rx_axis_tready;
assign ar1=rx_port ? rx_axis_tready:1'b1;
'''
for n in [0,1]:
    mac+=f'''eth_mac_1g_fifo #(.TX_FIFO_DEPTH(1024),.RX_FIFO_DEPTH(1024),.RX_FRAME_FIFO(1),.TX_FRAME_FIFO(1)) mac{n}(
 .rx_clk(phy{n}_rx_clk),.rx_rst(reset_rx{n}),.tx_clk(clk_125mhz),.tx_rst(rst_125mhz),
 .logic_clk(clk_125mhz),.logic_rst(rst_125mhz),
 .tx_axis_tdata({'tx_axis_tdata' if n==0 else "8'd0"}),.tx_axis_tkeep(1'b1),
 .tx_axis_tvalid({'tx_axis_tvalid' if n==0 else "1'b0"}),.tx_axis_tready({'tx_axis_tready' if n==0 else ''}),
 .tx_axis_tlast({'tx_axis_tlast' if n==0 else "1'b0"}),.tx_axis_tuser(1'b0),
 .rx_axis_tdata(axd{n}),.rx_axis_tvalid(av{n}),.rx_axis_tready(ar{n}),.rx_axis_tlast(al{n}),.rx_axis_tuser(au{n}),
 .gmii_rxd(rxd{n}),.gmii_rx_dv(rxc{n}[0]),.gmii_rx_er(rxc{n}[0]^rxc{n}[1]),
 .gmii_txd({'gmii_tx_data' if n==0 else ''}),.gmii_tx_en({'gmii_tx_en' if n==0 else ''}),.gmii_tx_er({'gmii_tx_er' if n==0 else ''}),
 .rx_clk_enable(1'b1),.tx_clk_enable(1'b1),.rx_mii_select(1'b0),.tx_mii_select(1'b0),
 .rx_fifo_good_frame(gf{n}),.rx_error_bad_fcs(bf{n}),.tx_fifo_good_frame({'tf' if n==0 else ''}),
 .cfg_ifg(8'd12),.cfg_tx_enable(1'b1),.cfg_rx_enable(1'b1)
);
'''
status='''reg [31:0] frames0=0,frames1=0,txframes=0,fcs0=0,fcs1=0,arpfails=0,uptime=0;
reg [26:0] uptime_div=0;
always @(posedge clk_125mhz)begin
 if(rst_125mhz)begin frames0<=0;frames1<=0;txframes<=0;fcs0<=0;fcs1<=0;arpfails<=0;uptime<=0;uptime_div<=0;end
 else begin
  if(gf0)frames0<=frames0+1;if(gf1)frames1<=frames1+1;if(tf)txframes<=txframes+1;
  if(bf0)fcs0<=fcs0+1;if(bf1)fcs1<=fcs1+1;if(arp_error)arpfails<=arpfails+1;
  if(uptime_div==124999999)begin uptime_div<=0;uptime<=uptime+1;end else uptime_div<=uptime_div+1;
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
always @(posedge clk_125mhz)begin
 sck_sync<={sck_sync[1:0],spi_sck};mosi_sync<={mosi_sync[1:0],spi_mosi};
 if(rst_125mhz)capture_freeze<=0;
 if(!sck_sync[1])begin if(spi_gap!=65535)spi_gap<=spi_gap+1;end else spi_gap<=0;
 if(rst_125mhz || (spi_gap>25000 && !sck_sync[1]))begin spi_active<=0;start_response<=0;inbits<=0;outbits<=0;end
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
'''
clocking='''wire gtx_clk,core_clk,rx0_clock,rx1_clock,pll_clk,pll_locked;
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
'''
ports=ports.replace('reg [18:0] reset_counter=0;',clocking+'reg [18:0] reset_counter=0;')
ports=ports.replace('always @(posedge clk_125mhz)','always @(posedge core_clk)')
ports=ports.replace('if(!(&reset_counter))','if(!pll_locked)reset_counter<=0;else if(!(&reset_counter))')
ports=ports.replace('wire rst_125mhz=!(&reset_counter);','wire rst_125mhz=!(&reset_counter)||!pll_locked;')
endpoint=endpoint.replace('dhcp_endpoint client(', 'dhcp_endpoint #(.CLK_HZ(62500000)) client(')
body=declarations+config+unused_ip+endpoint+mac+stack+status
body=body.replace('clk_125mhz','core_clk')
body=body.replace('.tx_clk(core_clk)', '.tx_clk(gtx_clk)')
body=body.replace('.SCLK(core_clk)', '.SCLK(gtx_clk)')
body=body.replace('phy0_rx_clk','rx0_clock').replace('phy1_rx_clk','rx1_clock')
body=body.replace('wire reset_rx0,reset_rx1;','wire reset_rx0,reset_rx1,reset_tx;\nsync_reset #(.N(4)) sr_tx(.clk(gtx_clk),.rst(rst_125mhz),.out(reset_tx));')
body=body.replace('.tx_rst(rst_125mhz)', '.tx_rst(reset_tx)')
body=body.replace('.SCLK(gtx_clk),.RST(rst_125mhz)', '.SCLK(gtx_clk),.RST(reset_tx)')
body=body.replace('124999999','62499999').replace('spi_gap>25000','spi_gap>12500')
(rtl/'mrv308_ip.v').write_text(license+'\n'+ports+body)
shutil.copyfile(b/'pll_generated/clock_pll.v',rtl/'clock_pll.v')
shutil.copyfile(b/'dhcp_endpoint.v',rtl/'dhcp_endpoint.v')
shutil.copyfile(b/'packet_capture.v',rtl/'packet_capture.v')
sources={p.stem:p for folder in [repo/'rtl',axis/'rtl'] for p in folder.glob('*.v')}
todo=['eth_mac_1g_fifo','udp_complete','eth_axis_rx','eth_axis_tx','sync_reset'];used=set()
while todo:
    name=todo.pop()
    if name in used:continue
    used.add(name);s=sources[name].read_text()
    shutil.copyfile(sources[name],rtl/(name+'.v'))
    for candidate in sources:
        if candidate not in used and re.search(r'\b'+re.escape(candidate)+r'\s*(?:#\s*\(|\w+\s*\()',s):todo.append(candidate)
print('RTL DEPENDENCIES',len(used))
# HqFPGA checks disabled conditional branches before constant folding.  Replace
# RHS slices of optional FIFO metadata by equivalent width-truncated shifts.
# This keeps enabled metadata semantics and avoids out-of-range disabled slices.
for name in ['axis_async_fifo.v','axis_fifo.v']:
    p=rtl/name
    if p.exists():
        s=p.read_text()
        for field in ['ID','DEST']:
            s=s.replace('m_axis['+field+'_OFFSET +: '+field+'_WIDTH]', '(m_axis >> '+field+'_OFFSET)')
        p.write_text(s)
# Split receive CRC/FCS comparison from the frame-control path.  All AXIS
# outputs and status are delayed together, preserving the frame and bad-FCS drop.
p=rtl/'axis_gmii_rx.v';s=p.read_text()
old='''                    end else if ({gmii_rxd_d0, gmii_rxd_d1, gmii_rxd_d2, gmii_rxd_d3} == ~crc_next) begin
                        // FCS good
                        m_axis_tuser_next = 1'b0;
                    end else begin
                        // FCS bad
                        m_axis_tuser_next = 1'b1;
                        error_bad_frame_next = 1'b1;
                        error_bad_fcs_next = 1'b1;
                    end'''
assert old in s
s=s.replace(old,'''                    end else begin
                        // FCS decision is merged with the delayed final beat below.
                        m_axis_tuser_next = 1'b0;
                    end''')
pipeline='''// MRV308: one coherent output stage to meet SL2-12E receive timing.
reg crc_match_reg=0;
reg [DATA_WIDTH-1:0] data_pipe=0;
reg valid_pipe=0,last_pipe=0,user_pipe=0,bad_frame_pipe=0,bad_fcs_pipe=0,start_pipe=0;
reg [PTP_TS_WIDTH-1:0] ptp_pipe=0;
always @(posedge clk)begin
 crc_match_reg <= {gmii_rxd_d0,gmii_rxd_d1,gmii_rxd_d2,gmii_rxd_d3}==~crc_next;
 data_pipe<=m_axis_tdata_reg;valid_pipe<=m_axis_tvalid_reg;last_pipe<=m_axis_tlast_reg;
 user_pipe<=m_axis_tuser_reg | (m_axis_tlast_reg && !crc_match_reg);
 bad_frame_pipe<=error_bad_frame_reg | (m_axis_tlast_reg && !crc_match_reg);
 bad_fcs_pipe<=m_axis_tlast_reg && !m_axis_tuser_reg && !crc_match_reg;
 ptp_pipe<=ptp_ts_reg;start_pipe<=start_packet_reg;
 if(rst)begin valid_pipe<=0;last_pipe<=0;user_pipe<=0;bad_frame_pipe<=0;bad_fcs_pipe<=0;start_pipe<=0;end
end
'''
s=s.replace('assign m_axis_tdata = m_axis_tdata_reg;',pipeline+'\nassign m_axis_tdata = data_pipe;')
s=s.replace('assign m_axis_tvalid = m_axis_tvalid_reg;','assign m_axis_tvalid = valid_pipe;')
s=s.replace('assign m_axis_tlast = m_axis_tlast_reg;','assign m_axis_tlast = last_pipe;')
s=s.replace('assign m_axis_tuser = PTP_TS_ENABLE ? {ptp_ts_reg, m_axis_tuser_reg} : m_axis_tuser_reg;','assign m_axis_tuser = PTP_TS_ENABLE ? {ptp_pipe, user_pipe} : user_pipe;')
s=s.replace('assign start_packet = start_packet_reg;','assign start_packet = start_pipe;')
s=s.replace('assign error_bad_frame = error_bad_frame_reg;','assign error_bad_frame = bad_frame_pipe;')
s=s.replace('assign error_bad_fcs = error_bad_fcs_reg;','assign error_bad_fcs = bad_fcs_pipe;')
p.write_text(s)
shutil.copyfile(repo/'COPYING',b/'ETHERNET_LICENSE.txt')
shutil.copyfile(axis/'COPYING',b/'AXIS_LICENSE.txt')
pin={'clk_125mhz':'E1','phy0_rx_clk':'M1','phy0_rx_ctl':'B1','phy0_tx_clk':'F2','phy0_tx_ctl':'F1',
     'phy1_rx_clk':'M2','phy1_rx_ctl':'K2','phy1_tx_clk':'N1','phy1_tx_ctl':'N2','spi_sck':'M6','spi_mosi':'L6','spi_miso':'N5'}
for n,(rx,tx) in enumerate([(['C2','C1','D2','D1'],['G2','G1','J2','J1']),(['K1','L2','L1','L3'],['P1','P2','R1','T2'])]):
 for i in range(4):pin[f'phy{n}_rxd[{i}]']=rx[i];pin[f'phy{n}_txd[{i}]']=tx[i]
(b/'pins.upc').write_text('\n'.join('phycst.pin.set {'+n+'} '+p for n,p in pin.items())+'\n')
(b/'timing.sdc').write_text('''create_clock -name ref25 -period 40.000 [get_ports {clk_125mhz}]
create_clock -name sys125 -period 8.000 [get_pins {clock_generator/PLLInst_0/CLKOP}]
create_clock -name rx0 -period 8.000 [get_ports {phy0_rx_clk}]
create_clock -name rx1 -period 8.000 [get_ports {phy1_rx_clk}]
create_clock -name sys62 -period 16.000 [get_pins {core_divide_reg/Q}]
# MAC/core transfers use asynchronous frame FIFOs and synchronizers, including reset.
set_clock_groups -asynchronous -group {ref25} -group {sys125} -group {sys62} -group {rx0} -group {rx1}
''')
build='cd {'+b.as_posix()+'}\ndv.setup SEALION SL2-12E-8F256C\ndesign.analyze [glob rtl/*.v]\ndesign.rtlsyn\nsdc.read timing.sdc\ndesign.tdomap\nupc.read pins.upc\ndesign.pack\ndesign.place -effort high\ndesign.route -effort extra\nnl.report\nta.report\ndesign.bitgen mrv308_ip.bit\nxist_bit2svf mrv308_ip.bit mrv308_ip_vendor.svf\nexit\n'
(b/'build.tcl').write_text(build)
