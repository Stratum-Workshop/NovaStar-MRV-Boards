// Reset release with a synchronous slave that still has stale data in its response.
`timescale 1ns/1ps
module tb_rv32_reset;
reg clk=0,rst=1;
always #5 clk=~clk;
wire valid,retire,trap;
wire [31:0] addr;
reg ready=0;
reg [31:0] data=0;
integer retired=0,failures=0;
rv32_core dut(.clk(clk),.rst(rst),.mem_valid(valid),.mem_addr(addr),
 .mem_ready(ready),.mem_rdata(data),.retire(retire),.trap(trap));
always @(posedge clk) begin
    ready<=valid;
    // The device returns zero while reset, then NOP and an endless JAL loop.
    // An unsolicited reset-time request must not be consumed on reset release.
    if(rst) data<=0;
    else if(valid) data<=addr==0 ? 32'h00000013 : 32'h0000006f;
    if(retire) retired<=retired+1;
end
task boot;
integer before;
begin
    rst=1;repeat(8) @(negedge clk);
    before=retired;rst=0;
    repeat(40) @(negedge clk);
    if(trap || retired-before<3) begin
        failures=failures+1;
        $display("FAIL: stale response consumed after reset, trap=%b retired=%d",trap,retired-before);
    end
end
endtask
initial begin
    boot;
    boot;
    $display("Reset response regression: %d failures -> %s",failures,failures ? "FAIL":"PASS");
    $finish;
end
endmodule
