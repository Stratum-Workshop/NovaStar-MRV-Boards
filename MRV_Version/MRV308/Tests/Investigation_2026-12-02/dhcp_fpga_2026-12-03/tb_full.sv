`timescale 1ns/1ps
module tb_full;
reg clk=0;always #20 clk=~clk;
reg rclk=0;initial begin #2;forever #4 rclk=~rclk;end
reg [3:0] rd=0;reg rc=0;
wire tc0,tc1;wire [3:0] td0,td1;wire tctl0,tctl1;
tri miso;
reg sck=0,mosi=0;
mrv308_ip dut(.clk_125mhz(clk),.phy0_rx_clk(rclk),.phy0_rxd(rd),.phy0_rx_ctl(rc),
 .phy1_rx_clk(rclk),.phy1_rxd(4'd0),.phy1_rx_ctl(1'b0),
 .phy0_tx_clk(tc0),.phy0_txd(td0),.phy0_tx_ctl(tctl0),
 .phy1_tx_clk(tc1),.phy1_txd(td1),.phy1_tx_ctl(tctl1),
 .spi_sck(sck),.spi_mosi(mosi),.spi_miso(miso));
defparam dut.client.CLK_HZ=1000;
reg [3:0] lo;reg active=0,ctl_lo;integer logfd,txframes=0;
initial logfd=$fopen("full_tx_frames.hex","w");
always @(posedge tc0)begin
 #0.1;lo=td0;ctl_lo=tctl0;
 @(negedge tc0);#0.1;
 if(ctl_lo)begin $fwrite(logfd,"%02x",{td0,lo});active=1;end
 else if(active)begin $fwrite(logfd,"\n");$fflush(logfd);active=0;txframes=txframes+1;end
end
reg [7:0] frame[0:4095];integer size;
task send_frame(input integer n);
 begin
  for(integer i=0;i<7;i=i+1)send_byte(8'h55,1);
  send_byte(8'hd5,1);
  for(integer i=0;i<n;i=i+1)send_byte(frame[i],1);
  send_byte(0,0);repeat(16)@(posedge rclk);
 end
endtask
task send_byte(input [7:0] b,input v);
 begin @(negedge rclk);#1;rd=b[3:0];rc=v;@(posedge rclk);#1;rd=b[7:4];end
endtask
task spi_byte(input [7:0] b,output [7:0] value);
 begin
  value=0;
  for(integer j=7;j>=0;j=j-1)begin
   sck=0;mosi=b[j];#100;sck=1;#100;value={value[6:0],miso};sck=0;
  end
 end
endtask
reg [7:0] status[0:95];reg [7:0] cap[0:527];reg [7:0] discard;integer capfd;
initial begin
 repeat(16)@(posedge clk);force dut.reset_counter=19'h7ffff;
 repeat(32)@(posedge clk);release dut.reset_counter;
 wait(txframes==1);
 $readmemh("bad_offer.hex",frame,0,345);send_frame(346);
 repeat(100)@(posedge clk);
 if(dut.offers!=0 || dut.fcs0!=1)$fatal(1,"bad FCS was not rejected");
 $readmemh("offer.hex",frame,0,345);send_frame(346);
 wait(txframes==2);
 $readmemh("ack.hex",frame,0,345);send_frame(346);
 wait(dut.bound);
 if(dut.local_ip!=32'hc0a801c8)$fatal(1,"full stack DHCP IP");
 $readmemh("arp.hex",frame,0,63);send_frame(64);
 wait(txframes==3);
 $readmemh("udp.hex",frame,0,301);send_frame(302);
 wait(dut.echo_tx==1);wait(txframes==4);
 if(dut.fcs0!=1 || dut.offers!=1 || dut.acks!=1 || dut.echo_rx!=1)$fatal(1,"full stack counters");
 force dut.spi_gap=16'hffff;repeat(4)@(posedge clk);release dut.spi_gap;
 spi_byte(8'ha5,discard);
 for(integer j=0;j<96;j=j+1)spi_byte(0,status[j]);
 if({status[0],status[1],status[2],status[3]}!==32'h4d525633 || !status[4][0] ||
    {status[16],status[17],status[18],status[19]}!==32'hc0a801c8)begin
  for(integer j=0;j<24;j=j+1)$write("%02x",status[j]);$display("");
  $fatal(1,"SPI diagnostic snapshot");
 end
 $display("PASS_SPI: MRV3 diagnostic snapshot includes leased IPv4 and bound state");
 #250000;spi_byte(8'ha8,discard);#250000;spi_byte(8'ha6,discard);
 for(integer j=0;j<528;j=j+1)spi_byte(0,cap[j]);
 if({cap[0],cap[1],cap[2],cap[3]}!==32'h4d524334 || {cap[4],cap[5]}!==16'd298)$fatal(1,"RX capture header");
 for(integer j=0;j<298;j=j+1)if(cap[16+j]!==frame[j])$fatal(1,"RX capture byte %d",j);
 #250000;spi_byte(8'ha7,discard);
 for(integer j=0;j<528;j=j+1)spi_byte(0,cap[j]);
 if({cap[0],cap[1],cap[2],cap[3]}!==32'h4d544334 || {cap[4],cap[5]}!==16'd354)$fatal(1,"TX capture header");
 capfd=$fopen("sim_capture_tx.hex","w");
 for(integer j=0;j<354;j=j+1)$fwrite(capfd,"%02x",cap[16+j]);$fclose(capfd);
 $display("PASS_CAPTURE: complete RX frame and first TX frame read through SPI");
 $display("PASS_FULL: Ethernet FCS, RGMII DDR, DHCP lease, ARP reply, UDP echo; ip=%h frames=%d",dut.local_ip,txframes);
 $fclose(logfd);$finish;
end
initial begin #5000000;$fatal(1,"full stack timeout state=%d disc=%d off=%d ack=%d frames=%d badfcs=%d rxframes=%d",dut.dhcp_state,dut.discovers,dut.offers,dut.acks,txframes,dut.fcs0,dut.frames0);end
endmodule
