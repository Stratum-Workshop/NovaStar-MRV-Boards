# MRV308 pinout

- [Confirmed FPGA map, CSV](FPGA_CONFIRMED_PINOUT.csv) and [JSON](FPGA_CONFIRMED_PINOUT.json).
- [Original Workbench connection map](MRV308.fpgamap.json), historically titled `RX708 / MRV308`.
- [Measured connections with package pins](fpga_measured_connections_with_package.csv).
- [Connections](connections.csv) and [connectivity notes](connectivity_paths.md).
- [SL2-12E package map](SL2-12E-8F256C_pinout.html).
- [JTAG header photograph](JTAG_Pinout.jpg).
- [Component markings](Chip_Markings.txt).

Verified service-Pico wiring:

| Pico | Signal |
|---|---|
| GP18 | FPGA TDO |
| GP19 | FPGA TCK |
| GP20 | FPGA TMS |
| GP21 | FPGA TDI |
| GP10 | GD32 SWDIO |
| GP11 | GD32 SWCLK |
| GP6 | GD32 NRST, low/Hi-Z only |
| GP14 | External board-power relay control, active-high |
| GND | Common ground |

GP14 drives the verified relay control circuit, not the board supply directly.
SPI/MDIO wiring depends on the selected tool: check its source and report.
[RP2040_PINOUT.txt](RP2040_PINOUT.txt) is an early note; use the table above and the
2026-12-14 JTAG report for the service bridge.

The complete four-signal JH5-to-BGA mapping for `Pin_Control_Test` remains unverified.
Unresolved map entries must not be treated as measured connections.
