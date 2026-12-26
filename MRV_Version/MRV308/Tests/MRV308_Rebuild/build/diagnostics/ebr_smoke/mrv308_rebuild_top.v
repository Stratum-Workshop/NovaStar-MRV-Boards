
module mrv308_rebuild_top(input clk_125mhz,spi_sck,spi_mosi,spi_cs_n,inout spi_miso);
wire pc,locked,core_clk;
pll clock_generator(.CLKI(clk_125mhz),.CLKOP(pc),.LOCK(locked));
reg divide=0;
always @(posedge pc) divide<=~divide;
xsDCC core_clock(.CLKI(divide),.CE(1'b1),.CLKO(core_clk));
reg [18:0] reset_counter=0;
always @(posedge core_clk) if(!locked) reset_counter<=0;else if(!(&reset_counter)) reset_counter<=reset_counter+1;
wire rst=!(&reset_counter)||!locked;
wire [15:0] ba; wire br,bw,mis,oe;wire [7:0] wd;
reg [7:0] rd=0;
assign spi_miso=oe?mis:1'bz;
spi_regs_slave spi(.clk(core_clk),.rst(rst),.spi_sck(spi_sck),.spi_mosi(spi_mosi),.spi_cs_n(spi_cs_n),
 .spi_miso(mis),.spi_miso_oe(oe),.bus_addr(ba),.bus_rd(br),.bus_wr(bw),.bus_wdata(wd),.bus_rdata(rd),.events(8'd0));
reg [9:0] addr=0;
reg [7:0] scratch=0;
always @(posedge core_clk) begin
 if(bw&&ba==16'h12) addr[9:8]<=wd[1:0];
 if(bw&&ba==16'h13) addr[7:0]<=wd;
 if(bw&&ba==16'h1f) scratch<=wd;
end
reg [7:0] ram[0:1023];reg [7:0] q;
integer i;
initial for(i=0;i<1024;i=i+1) ram[i]=i ^ 8'ha5;
always @(posedge core_clk) begin
 if(bw&&ba==16'h17) ram[addr]<=wd;
 q<=ram[addr];
end
wire [17:0] q18;
wire [17:0] d18={2'b0,wd,wd};
wire [12:0] a18={addr[8:0],2'b0,2'b11};
xsBRAM8KS #(.DATA_WIDTH(18),.REGMODE("NOREG"),.WRITEMODE("READBEFOREWRITE"),
 .INITVAL_00("0x00000000000000000000000000000000000000000000000000000000000000000000002AA55155AA")) explicit_ram(
 .DI0(d18[0]),.DO0(q18[0]),
 .DI1(d18[1]),.DO1(q18[1]),
 .DI2(d18[2]),.DO2(q18[2]),
 .DI3(d18[3]),.DO3(q18[3]),
 .DI4(d18[4]),.DO4(q18[4]),
 .DI5(d18[5]),.DO5(q18[5]),
 .DI6(d18[6]),.DO6(q18[6]),
 .DI7(d18[7]),.DO7(q18[7]),
 .DI8(d18[8]),.DO8(q18[8]),
 .DI9(d18[9]),.DO9(q18[9]),
 .DI10(d18[10]),.DO10(q18[10]),
 .DI11(d18[11]),.DO11(q18[11]),
 .DI12(d18[12]),.DO12(q18[12]),
 .DI13(d18[13]),.DO13(q18[13]),
 .DI14(d18[14]),.DO14(q18[14]),
 .DI15(d18[15]),.DO15(q18[15]),
 .DI16(d18[16]),.DO16(q18[16]),
 .DI17(d18[17]),.DO17(q18[17]),
 .AD0(a18[0]),
 .AD1(a18[1]),
 .AD2(a18[2]),
 .AD3(a18[3]),
 .AD4(a18[4]),
 .AD5(a18[5]),
 .AD6(a18[6]),
 .AD7(a18[7]),
 .AD8(a18[8]),
 .AD9(a18[9]),
 .AD10(a18[10]),
 .AD11(a18[11]),
 .AD12(a18[12]),
 .CE(1'b1),.OCE(1'b1),.CLK(core_clk),.WE(bw&&ba==16'h1b),.CS2(1'b0),.CS1(1'b0),.CS0(1'b0),.RST(1'b0));
reg [31:0] rw=0;reg [1:0] lane=0;reg brq=0;
reg [31:0] ticks=0;
always @(posedge core_clk) begin
 ticks<=ticks+1;brq<=br;
 if(br) begin
  lane<=ba[1:0];
  case(ba[15:2])
   0:rw<=32'h4d524231;
   1:rw<=32'heeb01215;
   2:rw<={31'd0,locked};
   3:rw<=ticks;
   4:rw<={22'd0,addr};
   5:rw<={24'd0,q};
   6:rw<={14'd0,q18};
   7:rw<={24'd0,scratch};
   default:rw<=0;
  endcase
 end
 if(brq) case(lane) 0:rd<=rw[31:24];1:rd<=rw[23:16];2:rd<=rw[15:8];3:rd<=rw[7:0];endcase
end
endmodule
