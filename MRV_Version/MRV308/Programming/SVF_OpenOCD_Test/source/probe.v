// Minimal SRAM programming test: no user pin is actively driven.
module probe(inout pad);
assign pad = 1'bz;
endmodule
