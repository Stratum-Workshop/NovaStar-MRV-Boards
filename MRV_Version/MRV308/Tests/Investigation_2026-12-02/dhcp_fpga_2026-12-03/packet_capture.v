// Passive frame tap. RAM is written in the stream clock domain and read by SPI.
module packet_capture(
 input wire clk,rst,input wire [7:0] data,input wire valid,last,freeze,
 input wire read_clk,input wire [8:0] read_addr,output reg [7:0] read_data,
 output reg [9:0] length=0,output reg [31:0] frames=0
);
(* ram_style="block" *) reg [7:0] mem[0:511];
reg active=0;
reg [10:0] index=0;
always @(posedge read_clk)read_data<=mem[read_addr];
wire [8:0] write_addr=active?index[8:0]:9'd0;
always @(posedge clk)if(!rst && valid && (!freeze||active) && (!active||index<512))mem[write_addr]<=data;
always @(posedge clk)begin
 if(rst)begin active<=0;index<=0;length<=0;frames<=0;end
 else if(!freeze || active)begin
  if(valid)begin
   if(!active)begin index<=1;active<=1;end
   else if(index<2047)index<=index+1;
  end
  if(last && (active||valid))begin
   length<=index+(valid?1:0)>512 ? 512 : index+(valid?1:0);
   frames<=frames+1;active<=0;index<=0;
  end
 end
end
endmodule
