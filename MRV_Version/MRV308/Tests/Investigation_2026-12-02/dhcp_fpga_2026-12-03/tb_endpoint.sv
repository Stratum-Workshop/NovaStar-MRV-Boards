`timescale 1ns/1ps
module tb_endpoint;
reg clk=0;always #4 clk=~clk;
reg rst=1;
reg rx_hdr_valid=0;wire rx_hdr_ready;
reg [31:0] rx_source_ip=32'hc0a80101,rx_dest_ip=32'hffffffff;
reg [15:0] rx_source_port=67,rx_dest_port=68,rx_length=308;
reg [7:0] rx_data=0;reg rx_valid=0,rx_last=0,rx_user=0;wire rx_ready;
wire tx_hdr_valid;reg tx_hdr_ready=1;wire [31:0] tx_source_ip,tx_dest_ip;
wire [15:0] tx_source_port,tx_dest_port,tx_length;
wire [7:0] tx_data;wire tx_valid,tx_last;reg tx_ready=1;
wire bound,rx_port;wire [1:0] dhcp_state;
wire [31:0] local_ip,subnet_mask,gateway_ip,server_ip,lease_seconds;
wire [31:0] discovers,offers,acks,echo_rx,echo_tx;
dhcp_endpoint #(.CLK_HZ(1000)) dut(
 .clk(clk),.rst(rst),.rx_hdr_valid(rx_hdr_valid),.rx_hdr_ready(rx_hdr_ready),
 .rx_source_ip(rx_source_ip),.rx_dest_ip(rx_dest_ip),.rx_source_port(rx_source_port),.rx_dest_port(rx_dest_port),.rx_length(rx_length),
 .rx_data(rx_data),.rx_valid(rx_valid),.rx_last(rx_last),.rx_user(rx_user),.rx_ready(rx_ready),
 .tx_hdr_valid(tx_hdr_valid),.tx_hdr_ready(tx_hdr_ready),.tx_source_ip(tx_source_ip),.tx_dest_ip(tx_dest_ip),
 .tx_source_port(tx_source_port),.tx_dest_port(tx_dest_port),.tx_length(tx_length),
 .tx_data(tx_data),.tx_valid(tx_valid),.tx_last(tx_last),.tx_ready(tx_ready),
 .bound(bound),.local_ip(local_ip),.subnet_mask(subnet_mask),.gateway_ip(gateway_ip),.server_ip(server_ip),.lease_seconds(lease_seconds),
 .rx_port(rx_port),.dhcp_state(dhcp_state),.discover_count(discovers),.offer_count(offers),.ack_count(acks),.echo_rx_count(echo_rx),.echo_tx_count(echo_tx)
);
integer cycles=0,headers=0,finished=0,cap_index=0;
reg [7:0] capture[0:16383];
integer starts[0:15],sizes[0:15];
reg [15:0] ports[0:15],lengths[0:15];
reg [31:0] destinations[0:15];
always @(negedge clk)begin
 cycles=cycles+1;tx_ready=(cycles%4!=0);tx_hdr_ready=(cycles%5!=0);
 if(cycles>40000)$fatal(1,"simulation timeout");
end
always @(posedge clk)if(!rst)begin
 if(tx_hdr_valid && tx_hdr_ready)begin
  starts[headers]=cap_index;ports[headers]=tx_dest_port;lengths[headers]=tx_length;destinations[headers]=tx_dest_ip;
  headers=headers+1;
 end
 if(tx_valid && tx_ready)begin
  capture[cap_index]=tx_data;cap_index=cap_index+1;
  if(tx_last)begin sizes[finished]=cap_index-starts[finished];finished=finished+1;end
 end
end
reg [7:0] packet[0:1023];
integer i;
task make_dhcp(input [7:0] mt,input bad_xid,input bad_server);
 begin
  for(integer n=0;n<300;n=n+1)packet[n]=0;
  packet[0]=2;packet[1]=1;packet[2]=6;
  packet[4]=8'h4d;packet[5]=8'h52;packet[6]=8'h56;packet[7]=bad_xid ? 8'h30:8'h31;
  packet[16]=192;packet[17]=168;packet[18]=1;packet[19]=200;
  packet[28]=2;packet[29]=8'h4d;packet[30]=8'h52;packet[31]=8'h56;packet[32]=3;packet[33]=8'h08;
  packet[236]=8'h63;packet[237]=8'h82;packet[238]=8'h53;packet[239]=8'h63;
  packet[240]=53;packet[241]=1;packet[242]=mt;
  packet[243]=54;packet[244]=4;packet[245]=192;packet[246]=168;packet[247]=1;packet[248]=bad_server ? 2:1;
  packet[249]=1;packet[250]=4;packet[251]=255;packet[252]=255;packet[253]=255;packet[254]=0;
  packet[255]=3;packet[256]=4;packet[257]=192;packet[258]=168;packet[259]=1;packet[260]=1;
  packet[261]=51;packet[262]=4;packet[263]=0;packet[264]=0;packet[265]=0;packet[266]=10;
  packet[267]=255;
 end
endtask
task send_packet(input integer size,input [15:0] sport,input [15:0] dport,input [31:0] dip);
 begin
  @(negedge clk);rx_source_port=sport;rx_dest_port=dport;rx_dest_ip=dip;rx_length=size+8;rx_hdr_valid=1;
  @(posedge clk);while(!rx_hdr_ready)@(posedge clk);
  @(negedge clk);rx_hdr_valid=0;
  for(integer n=0;n<size;n=n+1)begin
   rx_data=packet[n];rx_valid=1;rx_last=(n==size-1);
   @(posedge clk);while(!rx_ready)@(posedge clk);
   @(negedge clk);
  end
  rx_valid=0;rx_last=0;repeat(3)@(posedge clk);
 end
endtask
initial begin
 repeat(8)@(posedge clk);@(negedge clk);rst=0;
 wait(finished==1);@(negedge clk);
 if(sizes[0]!=300 || capture[starts[0]+242]!=1 || ports[0]!=67 || destinations[0]!=32'hffffffff)$fatal(1,"DHCP discover");
 if({capture[28],capture[29],capture[30],capture[31],capture[32],capture[33]}!=48'h024d52560308)$fatal(1,"client MAC");
 make_dhcp(2,1,0);send_packet(300,67,68,32'hffffffff);
 if(offers!=0 || bound)$fatal(1,"accepted wrong XID");
 make_dhcp(2,0,0);send_packet(300,67,68,32'hffffffff);
 wait(finished==2);@(negedge clk);
 if(offers!=1 || capture[starts[1]+242]!=3 || capture[starts[1]+259]!=50 || capture[starts[1]+264]!=200)$fatal(1,"DHCP request");
 make_dhcp(5,0,1);send_packet(300,67,68,32'hffffffff);
 if(bound)$fatal(1,"accepted wrong DHCP server");
 make_dhcp(5,0,0);send_packet(300,67,68,32'hffffffff);
 if(!bound || local_ip!=32'hc0a801c8 || subnet_mask!=32'hffffff00 || gateway_ip!=32'hc0a80101 || lease_seconds!=10 || acks!=1)$fatal(1,"DHCP ACK lease");
 for(i=0;i<256;i=i+1)packet[i]=(i*37)^8'ha5;
 send_packet(256,34567,8080,32'hc0a801c8);
 wait(finished==3);@(negedge clk);
 if(echo_rx!=1 || echo_tx!=1 || sizes[2]!=256 || ports[2]!=34567 || destinations[2]!=32'hc0a80101)$fatal(1,"UDP echo header");
 for(i=0;i<256;i=i+1)if(capture[starts[2]+i]!==packet[i])$fatal(1,"UDP echo payload at %0d",i);
 send_packet(16,34567,8080,32'hc0a801c9);
 repeat(50)@(posedge clk);if(echo_rx!=1)$fatal(1,"wrong destination IP accepted");
 repeat(11000)@(posedge clk);
 if(bound || local_ip!=0)$fatal(1,"expired lease retained");
 $display("PASS: DHCP DISCOVER/OFFER/REQUEST/ACK, wrong XID/server, lease expiry, UDP echo payload and backpressure, destination filter");
 $finish;
end
endmodule
