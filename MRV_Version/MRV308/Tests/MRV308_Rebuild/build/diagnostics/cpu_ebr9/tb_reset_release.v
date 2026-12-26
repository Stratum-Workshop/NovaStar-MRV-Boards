`timescale 1ns/1ps
module tb_cpu_probe;
xsGSR xsGSR_INST(.GSR(1'b1));
xsPWR xsPWR_INST(.PUR(1'b1));
reg clk=0, rst=1, hold_cpu=1;
always #8 clk=~clk;
reg [12:0] addr=0;
reg [15:0] bus_addr=0;
reg bus_rd=0, bus_wr=0;
reg [7:0] bus_wdata=0;
wire [31:0] probe_word, spi_word, boot_word;
wire [15:0] restarts;
reg [31:0] original_b;
integer fails=0;
mrv_soc #(.INIT0("../fpga_fw/build/fw_lane0.hex"), .INIT1("../fpga_fw/build/fw_lane1.hex"),
          .INIT2("../fpga_fw/build/fw_lane2.hex"), .INIT3("../fpga_fw/build/fw_lane3.hex"),
          .INITB0("../fpga_fw/build/fw_lane0b.hex"), .INITB1("../fpga_fw/build/fw_lane1b.hex"),
          .INITB2("../fpga_fw/build/fw_lane2b.hex"), .INITB3("../fpga_fw/build/fw_lane3b.hex")) dut(
    .clk(clk), .rst(rst), .uptime_us(48'd0), .bus_addr(bus_addr), .bus_rd(bus_rd),
    .bus_pop(1'b0), .bus_wr(bus_wr), .bus_wdata(bus_wdata), .spi_word(spi_word), .fp_peer_ip(32'd0),
    .ev_clear(1'b0), .ev_clear_mask(8'd0), .cpu_restarts(restarts),
    .debug_hold(hold_cpu), .probe_addr(addr), .probe_word(probe_word), .boot_fetch_word(boot_word),
    .rx_clk(clk), .rx_rst(rst), .rx_tdata(8'd0), .rx_tvalid(1'b0),
    .rx_tlast(1'b0), .rx_tuser(1'b0), .tx_clk(clk), .tx_rst(rst), .tx_tready(1'b1)
);
task check(input ok, input [255:0] label);
begin if (!ok) begin fails=fails+1; $display("FAIL %s",label); end end
endtask
task wr(input [15:0] a,input [7:0] d);
begin
    @(negedge clk);bus_addr=a;bus_wdata=d;bus_wr=1;
    @(negedge clk);bus_wr=0;repeat(3) @(negedge clk);
end
endtask
task word_wr(input [31:0] d);
begin wr(16'h48,d[31:24]);wr(16'h49,d[23:16]);wr(16'h4a,d[15:8]);wr(16'h4b,d[7:0]);end
endtask
initial begin
    repeat(20) @(negedge clk);rst=0;
    repeat(30) @(negedge clk);
    check(restarts===0 && boot_word===0,"CPU held before fetch");
    check(probe_word===32'h00005197,"bank A firmware init");
    word_wr(32'ha5c39e71);check(probe_word===32'ha5c39e71,"bank A word write");
    wr(16'h49,8'h55);check(probe_word===32'ha5559e71,"byte write preserves neighbours");
    word_wr(32'h00005197);
    addr=13'h1000;repeat(5) @(negedge clk);original_b=probe_word;
    word_wr(32'h11223344);check(probe_word===32'h11223344,"bank B word write");
    word_wr(original_b);addr=0;repeat(5) @(negedge clk);
    check(probe_word===32'h00005197,"bank A unaffected by bank B write");
    addr=13'h17ff;repeat(6) @(negedge clk);
    if(dut.mem_ready !== 1'b1) @(negedge clk);
    hold_cpu=0;repeat(30000) @(negedge clk);
    bus_addr=16'h108;bus_rd=1;@(negedge clk);bus_rd=0;#1;
    check(spi_word===32'h4d525633 && restarts===0,"real firmware boots after probe");
    $display("CPU probe: %d failures -> %s", fails, fails ? "FAIL":"PASS");
    $finish;
end
endmodule
