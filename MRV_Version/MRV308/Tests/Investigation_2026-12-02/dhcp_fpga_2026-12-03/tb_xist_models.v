`timescale 1ns/1ps
// Functional test models only; hardware synthesis uses the vendor primitives.
module mrv_pll_model(input CLKI,output reg CLKOP=0,output reg LOCK=0);
always #4 CLKOP=~CLKOP;
initial begin repeat(8)@(posedge CLKI);LOCK=1;end
endmodule
module xsDCC(input CLKI,CE,output CLKO);assign CLKO=CLKI&CE;endmodule
module xsIDDRX1(input D,SCLK,RST,output reg Q0=0,Q1=0);
reg p=0,n=0;
always @(negedge SCLK or posedge RST)if(RST)n<=0;else n<=D;
always @(posedge SCLK or posedge RST)if(RST)begin p<=0;Q0<=0;Q1<=0;end else begin p<=D;Q0<=p;Q1<=n;end
endmodule
module xsODDR(input D0,D1,RST,SCLK,output reg Q=0);
reg n=0;
always @(posedge SCLK)begin n<=D1;Q<=RST ? 0:D0;end
always @(negedge SCLK)Q<=RST ? 0:n;
endmodule
