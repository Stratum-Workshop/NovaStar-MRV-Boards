create_clock -name ref25 -period 40 [get_ports clk_125mhz]
create_clock -name sys125 -period 8 [get_pins {clock_generator/PLLInst_0/CLKOP}]
create_clock -name sys62 -period 16 [get_pins {divide_reg/Q}]
set_clock_groups -asynchronous -group {ref25} -group {sys125} -group {sys62}
