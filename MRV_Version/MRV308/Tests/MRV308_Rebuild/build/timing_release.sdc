# MRV308_Rebuild release profile timing constraints.
# 2026-12-15: RX constraints corrected for the working PHY value D08:15=0x0011:
# bit 3 is CLEAR, so RXC has no internal 2 ns delay. See evidence/fpga_research_2026-12-14.
# MRV_PHY_TIMING {"tx_mask":256,"tx_value":256,"rx_mask":8,"rx_value":0,"rx_input_min_ns":3.1,"rx_input_max_ns":4.9}
#
# Clock definitions keep the explicit-root style of the working DHCP build: HqFPGA crashed in
# ta_path(507) on a generated_clock chain (timing_generated_crash.sdc), so the 62.5 MHz core
# clock is declared directly on the divider register output.
create_clock -name ref25  -period 40.000 [get_ports {clk_125mhz}]
create_clock -name sys125 -period 8.000  [get_pins {clock_generator/PLLInst_0/CLKOP}]
create_clock -name sys62  -period 16.000 [get_pins {core_divide_reg/Q}]
create_clock -name rx0    -period 8.000  [get_ports {phy0_rx_clk}]

# All crossings between these domains go through 2-flop synchronisers, toggle handshakes
# (fast_path, cdc_bundle) or the verilog-ethernet async FIFOs (Gray pointers).
set_clock_groups -asynchronous -group {ref25} -group {sys125} -group {sys62} -group {rx0}

# ---------------------------------------------------------------------------------------
# RGMII I/O timing - REQUIRED for acceptance (OPT-05).
#
# RX: RTL8211F/FD D08:15 bit 3 controls the RXC delay (Linux realtek PHY driver).
# 0x0011 is edge-aligned; 0x0019 enables the additional delay and needs another SDC.
# Table 60, WITHOUT delay integrated: data/clock skew = -0.5..+0.5 ns.
# HqFPGA's DDR setup path launches on the preceding opposite edge. Represent the
# edge-aligned data at +4 ns from that edge, not at +2 ns as for a delayed RXC.
# At nominal 125 MHz, 45..55% duty adds +/-0.4 ns: min=4-0.5-0.4=3.1,
# max=4+0.5+0.4=4.9 ns. These same bounds constrain both DDR edges.
# ASSUMPTION: RXC/RXD board traces are length matched (no skew budget added; the layout is
# not documented). Re-check if the measured eye is narrower.
# (HqFPGA lets a later set_input_delay replace an earlier one unless -add_delay is given,
#  WARN SDC300, so every line after the first carries it.)
set_input_delay -clock rx0 -max 4.9 [get_ports {phy0_rxd[*] phy0_rx_ctl}]
set_input_delay -clock rx0 -min 3.1 -add_delay [get_ports {phy0_rxd[*] phy0_rx_ctl}]
set_input_delay -clock rx0 -clock_fall -max 4.9 -add_delay [get_ports {phy0_rxd[*] phy0_rx_ctl}]
set_input_delay -clock rx0 -clock_fall -min 3.1 -add_delay [get_ports {phy0_rxd[*] phy0_rx_ctl}]
#
# TX: TXC is forwarded edge-aligned by an ODDR (D0=1, D1=0) and the PHY adds the 2 ns TX
# delay (D08:11 = 0109). The PHY requirement for this mode is TskewT = -0.5..+0.5 ns (data to
# clock at the FPGA pins, Table 60, "without delay integrated").
# Tested 2026-12-05 on a mini design (TX ODDRs on the release pins): HqFPGA 3.0.5 accepts
#   create_generated_clock -name txc_fwd -source ... -divide_by 1 [get_ports {phy0_tx_clk}]
# without crashing but never times a port against it (txc_fwd shows "--"). Output ports ARE
# timed against sys125, so all six TX pins, TXC included, get the report-only bounds below
# (they cannot fail: setup slack ~ +6 ns, hold slack ~ +3.8 ns), and build/run_build.ps1
# reports their arrival times (tx_ports.rpt, ta.report -to {...}) and requires every pin to
# arrive within +/-0.5 ns of TXC (tx_skew_ps in build_record.json). That pin-to-pin skew is
# exactly TskewT. Mini design: all six pins arrive at 3803 ps (same ODDR, same clock tree).
set_output_delay -clock sys125 -max -2.0 [get_ports {phy0_txd[*] phy0_tx_ctl phy0_tx_clk}]
set_output_delay -clock sys125 -min 0.0 -add_delay [get_ports {phy0_txd[*] phy0_tx_ctl phy0_tx_clk}]
# ---------------------------------------------------------------------------------------

# SPI pins are sampled through 2-flop synchronisers in sys62; MISO is updated from sys62.
set_false_path -from [get_ports {spi_sck spi_mosi spi_cs_n}]
set_false_path -to   [get_ports {spi_miso}]
# PHY3 TX pins are constant in the release profile
set_false_path -to   [get_ports {phy1_txd[*] phy1_tx_ctl phy1_tx_clk}]
