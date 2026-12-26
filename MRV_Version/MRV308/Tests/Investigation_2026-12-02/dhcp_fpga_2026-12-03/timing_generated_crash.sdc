create_clock -name ref25 -period 40.000 [get_ports {clk_125mhz}]
create_generated_clock -name sys125 -source [get_ports {clk_125mhz}] -multiply_by 5 [get_pins {clock_generator/PLLInst_0/CLKOP}]
create_clock -name rx0 -period 8.000 [get_ports {phy0_rx_clk}]
create_clock -name rx1 -period 8.000 [get_ports {phy1_rx_clk}]
create_generated_clock -name sys62 -source [get_pins {clock_generator/PLLInst_0/CLKOP}] -divide_by 2 [get_pins {core_divide_reg/Q}]
# MAC/core transfers use asynchronous frame FIFOs and synchronizers, including reset.
set_clock_groups -asynchronous -group {ref25} -group {sys125} -group {sys62} -group {rx0} -group {rx1}
