// MRV308 volatile Ethernet test. Network processing is entirely in FPGA.
module dhcp_endpoint #(
    parameter CLK_HZ=125000000,
    parameter [47:0] MAC=48'h024d52560308,
    parameter [31:0] XID=32'h4d525631
)(
    input wire clk, rst,
    input wire rx_hdr_valid, output wire rx_hdr_ready,
    input wire [31:0] rx_source_ip, rx_dest_ip,
    input wire [15:0] rx_source_port, rx_dest_port, rx_length,
    input wire [7:0] rx_data, input wire rx_valid, rx_last, rx_user,
    output wire rx_ready,
    output wire tx_hdr_valid, input wire tx_hdr_ready,
    output wire [31:0] tx_source_ip, tx_dest_ip,
    output wire [15:0] tx_source_port, tx_dest_port, tx_length,
    output wire [7:0] tx_data, output wire tx_valid, tx_last,
    input wire tx_ready,
    output reg bound=0, output reg [31:0] local_ip=0,
    output reg [31:0] subnet_mask=32'hffffff00, gateway_ip=0,
    output reg [31:0] server_ip=0, lease_seconds=0,
    output reg rx_port=0, output reg [1:0] dhcp_state=0,
    output reg [31:0] discover_count=0, offer_count=0, ack_count=0,
    output reg [31:0] echo_rx_count=0, echo_tx_count=0
);
localparam TICK=CLK_HZ/1000;
reg [31:0] tick_count=0;
wire ms=tick_count==TICK-1;
reg [15:0] retry_ms=1000;
reg [9:0] second_ms=0;
reg [31:0] lease_left=0;
reg [31:0] offered_ip=0;
reg [2:0] request_tries=0;
reg send_pending=0;
reg [2:0] tx_state=0; // 0 idle, 1 header, 2 DHCP data, 3 echo data, 4 RAM wait
reg tx_echo=0, tx_request=0;
reg [10:0] tx_index=0;
reg [15:0] echo_size=0, echo_peer_port=0;
reg [31:0] echo_peer_ip=0;
reg echo_pending=0;
reg [7:0] echo_mem [0:511];
reg [7:0] echo_q;
always @(posedge clk) echo_q <= echo_mem[tx_index[8:0]];
reg rx_active=0;
reg [1:0] rx_kind=0;
reg [15:0] rx_index=0;
reg rx_bad=0;
reg [31:0] rx_peer_ip=0;
reg [31:0] boot_xid=0, yiaddr=0, cookie=0;
reg [47:0] client_mac=0;
reg [7:0] boot_op=0, boot_htype=0, boot_hlen=0, msg_type=0;
reg [31:0] opt_server=0, opt_mask=0, opt_router=0, opt_lease=0;
reg [7:0] opt_code=0,opt_len=0,opt_pos=0;
reg [1:0] opt_state=0;
reg opt_end=0;
wire good_dhcp=boot_op==2 && boot_htype==1 && boot_hlen==6 &&
    boot_xid==XID && client_mac==MAC && cookie==32'h63825363;
assign rx_hdr_ready=!rx_active && !echo_pending && !tx_echo;
assign rx_ready=rx_active;
assign tx_hdr_valid=tx_state==1;
assign tx_source_ip=tx_echo ? local_ip : 32'd0;
assign tx_dest_ip=tx_echo ? echo_peer_ip : 32'hffffffff;
assign tx_source_port=tx_echo ? 16'd8080 : 16'd68;
assign tx_dest_port=tx_echo ? echo_peer_port : 16'd67;
assign tx_length=tx_echo ? echo_size+16'd8 : 16'd308;
assign tx_valid=tx_state==2 || tx_state==3;
assign tx_last=tx_echo ? tx_index==echo_size-1 : tx_index==299;
assign tx_data=tx_echo ? echo_q : dhcp_byte(tx_index,tx_request,offered_ip,server_ip);

function [7:0] dhcp_byte;
 input [10:0] n;
 input req;
 input [31:0] ip,server;
 begin
  dhcp_byte=0;
  case(n)
   0:dhcp_byte=1; 1:dhcp_byte=1; 2:dhcp_byte=6;
   4:dhcp_byte=XID[31:24]; 5:dhcp_byte=XID[23:16];
   6:dhcp_byte=XID[15:8]; 7:dhcp_byte=XID[7:0];
   10:dhcp_byte=8'h80;
   28:dhcp_byte=MAC[47:40];29:dhcp_byte=MAC[39:32];30:dhcp_byte=MAC[31:24];
   31:dhcp_byte=MAC[23:16];32:dhcp_byte=MAC[15:8];33:dhcp_byte=MAC[7:0];
   236:dhcp_byte=8'h63;237:dhcp_byte=8'h82;238:dhcp_byte=8'h53;239:dhcp_byte=8'h63;
   240:dhcp_byte=53;241:dhcp_byte=1;242:dhcp_byte=req ? 3 : 1;
   243:dhcp_byte=61;244:dhcp_byte=7;245:dhcp_byte=1;
   246:dhcp_byte=MAC[47:40];247:dhcp_byte=MAC[39:32];248:dhcp_byte=MAC[31:24];
   249:dhcp_byte=MAC[23:16];250:dhcp_byte=MAC[15:8];251:dhcp_byte=MAC[7:0];
   252:dhcp_byte=55;253:dhcp_byte=5;254:dhcp_byte=1;255:dhcp_byte=3;
   256:dhcp_byte=6;257:dhcp_byte=51;258:dhcp_byte=54;
   259:dhcp_byte=req ? 50 : 255;260:dhcp_byte=req ? 4 : 0;
   261:dhcp_byte=req ? ip[31:24] : 0;262:dhcp_byte=req ? ip[23:16] : 0;
   263:dhcp_byte=req ? ip[15:8] : 0;264:dhcp_byte=req ? ip[7:0] : 0;
   265:dhcp_byte=req ? 54 : 0;266:dhcp_byte=req ? 4 : 0;
   267:dhcp_byte=req ? server[31:24] : 0;268:dhcp_byte=req ? server[23:16] : 0;
   269:dhcp_byte=req ? server[15:8] : 0;270:dhcp_byte=req ? server[7:0] : 0;
   271:dhcp_byte=req ? 255 : 0;
  endcase
 end
endfunction

always @(posedge clk) begin
 if(rst) begin
  tick_count<=0;retry_ms<=1000;second_ms<=0;lease_left<=0;
  bound<=0;local_ip<=0;subnet_mask<=32'hffffff00;gateway_ip<=0;server_ip<=0;
  lease_seconds<=0;offered_ip<=0;request_tries<=0;rx_port<=0;dhcp_state<=0;
  tx_state<=0;tx_echo<=0;tx_request<=0;tx_index<=0;send_pending<=0;
  rx_active<=0;rx_kind<=0;rx_index<=0;echo_pending<=0;
  discover_count<=0;offer_count<=0;ack_count<=0;echo_rx_count<=0;echo_tx_count<=0;
 end else begin
  if(ms) begin
   tick_count<=0;
   if(retry_ms!=0)retry_ms<=retry_ms-1;
   if(bound) begin
    if(second_ms==999) begin
     second_ms<=0;
     if(lease_left>1)lease_left<=lease_left-1;
     else begin bound<=0;local_ip<=0;dhcp_state<=0;retry_ms<=1;end
    end else second_ms<=second_ms+1;
   end
  end else tick_count<=tick_count+1;

  if(!bound && retry_ms==0 && !send_pending && tx_state==0) begin
   send_pending<=1;retry_ms<=4000;
   if(dhcp_state==0)begin dhcp_state<=1;rx_port<=0;end
   else if(dhcp_state==1)rx_port<=!rx_port;
   else if(dhcp_state==2)begin
    request_tries<=request_tries+1;
    if(request_tries==3)begin dhcp_state<=1;rx_port<=!rx_port;end
   end
  end

  if(tx_state==0) begin
   tx_index<=0;
   if(send_pending)begin
    tx_echo<=0;tx_request<=dhcp_state==2;tx_state<=1;send_pending<=0;
    if(dhcp_state!=2)discover_count<=discover_count+1;
   end else if(echo_pending)begin tx_echo<=1;tx_state<=1;end
  end else if(tx_state==1 && tx_hdr_ready)begin
   tx_state<=tx_echo ? 4 : 2;
  end else if(tx_state==4)tx_state<=3;
  else if((tx_state==2 || tx_state==3) && tx_ready)begin
   if(tx_last)begin
    tx_state<=0;
    if(tx_echo)begin echo_pending<=0;tx_echo<=0;echo_tx_count<=echo_tx_count+1;end
   end else begin
    tx_index<=tx_index+1;
    if(tx_echo)tx_state<=4;
   end
  end

  if(rx_hdr_valid && rx_hdr_ready)begin
   rx_active<=1;rx_index<=0;rx_bad<=0;rx_peer_ip<=rx_source_ip;
   rx_kind<=rx_source_port==67 && rx_dest_port==68 ? 1 :
      (bound && rx_dest_ip==local_ip && rx_dest_port==8080 && rx_length>8 && rx_length<=520 ? 2 : 0);
   if(bound && rx_dest_ip==local_ip && rx_dest_port==8080)begin
    echo_peer_ip<=rx_source_ip;echo_peer_port<=rx_source_port;echo_size<=rx_length-8;
   end
   boot_op<=0;boot_htype<=0;boot_hlen<=0;boot_xid<=0;yiaddr<=0;client_mac<=0;cookie<=0;
   msg_type<=0;opt_server<=0;opt_mask<=0;opt_router<=0;opt_lease<=0;
   opt_state<=0;opt_end<=0;opt_pos<=0;opt_code<=0;opt_len<=0;
  end
  if(rx_valid && rx_ready)begin
   rx_index<=rx_index+1;rx_bad<=rx_bad|rx_user;
   if(rx_kind==2 && rx_index<512)echo_mem[rx_index[8:0]]<=rx_data;
   if(rx_kind==1)begin
    case(rx_index)
     0:boot_op<=rx_data;1:boot_htype<=rx_data;2:boot_hlen<=rx_data;
    endcase
    if(rx_index>=4 && rx_index<=7)boot_xid<={boot_xid[23:0],rx_data};
    if(rx_index>=16 && rx_index<=19)yiaddr<={yiaddr[23:0],rx_data};
    if(rx_index>=28 && rx_index<=33)client_mac<={client_mac[39:0],rx_data};
    if(rx_index>=236 && rx_index<=239)cookie<={cookie[23:0],rx_data};
    if(rx_index>=240 && !opt_end)begin
     case(opt_state)
      0:begin
       if(rx_data==255)opt_end<=1;
       else if(rx_data!=0)begin opt_code<=rx_data;opt_state<=1;end
      end
      1:begin opt_len<=rx_data;opt_pos<=0;opt_state<=rx_data==0 ? 0 : 2;end
      2:begin
       if(opt_code==53 && opt_pos==0)msg_type<=rx_data;
       if(opt_pos<4)case(opt_code)
        1:opt_mask<={opt_mask[23:0],rx_data};
        3:opt_router<={opt_router[23:0],rx_data};
        51:opt_lease<={opt_lease[23:0],rx_data};
        54:opt_server<={opt_server[23:0],rx_data};
       endcase
       opt_pos<=opt_pos+1;
       if(opt_pos==opt_len-1)opt_state<=0;
      end
     endcase
    end
   end
   if(rx_last)begin
    rx_active<=0;
    if(!rx_bad && !rx_user)begin
     if(rx_kind==2 && rx_index+1==echo_size)begin
      echo_pending<=1;echo_rx_count<=echo_rx_count+1;
     end
     if(rx_kind==1 && rx_index>=240 && good_dhcp)begin
      if(msg_type==2 && dhcp_state==1 && yiaddr!=0)begin
       offered_ip<=yiaddr;server_ip<=opt_server!=0 ? opt_server : rx_peer_ip;
       offer_count<=offer_count+1;dhcp_state<=2;request_tries<=0;send_pending<=1;retry_ms<=4000;
      end
      if(msg_type==5 && dhcp_state==2 && (opt_server==0 || opt_server==server_ip))begin
       local_ip<=yiaddr!=0 ? yiaddr : offered_ip;bound<=1;dhcp_state<=3;
       subnet_mask<=opt_mask!=0 ? opt_mask : 32'hffffff00;gateway_ip<=opt_router;
       lease_seconds<=opt_lease!=0 ? opt_lease : 3600;
       lease_left<=opt_lease!=0 ? opt_lease : 3600;second_ms<=0;
       ack_count<=ack_count+1;send_pending<=0;
      end
      if(msg_type==6)begin bound<=0;local_ip<=0;dhcp_state<=1;retry_ms<=1000;send_pending<=0;end
     end
    end
   end
  end
 end
end
endmodule
