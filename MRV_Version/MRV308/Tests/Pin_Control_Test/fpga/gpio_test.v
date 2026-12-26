// Source prepared for four mapped HUB75 outputs. No pin locations are guessed.
// This file has not been loaded into the FPGA.
module gpio_test(output HLAT5, output HD3, output HB3, output HE3);
    wire osc;
    xsOSC #(.NOM_FREQ("2.03")) oscillator (
        .STDBY(1'b0), .SEDSTDBY(), .OSC(osc)
    );
    reg [20:0] count = 21'd0;
    always @(posedge osc) count <= count + 21'd1;
    // Distinct frequency ratios let Pico distinguish the four channels.
    assign HLAT5 = count[20];
    assign HD3   = count[19];
    assign HB3   = count[18];
    assign HE3   = count[17];
endmodule
