# Historical checkpoint: MRV308 FPGA DHCP and IPv4

Paused at the user's request on 2026-12-03. **At this checkpoint the new design
had not been loaded and no DHCP lease had been obtained.** Later successful
results supersede it: [DHCP_ETHERNET_REPORT.md](DHCP_ETHERNET_REPORT.md).
The requirements and state below describe that historical checkpoint.

## Requested continuation

1. DHCP, ARP, IPv4 and test UDP traffic must run entirely in FPGA.
2. Pico is a USB-SPI/SWD PC interface for PHY setup/diagnostics, not the IP stack.
3. The GigaDevice MCU may be used where required; MCU/FPGA replacement was authorized after preserving originals, which were already saved.
4. First RJ is connected through router/switch. Report the actual leased IP and wait for the user to confirm its VPN allowlist entry before PC Ethernet/IP traffic.
5. AmneziaVPN's 192.168.1.0/24 route outranks physical Ethernet 2. Avoid unnecessary route/VPN changes; the user adds the IP exception.

## Last verified state at the pause

- Factory FPGA configuration running; this step made no hardware calls.
- MCU application VTOR=0x08000D00; MCU/board Flash unchanged.
- Pico RAM-only SWD 1.0, signal pins released as inputs; GP10=SWDIO, GP11=SWCLK, GP6=NRST.
- PHY address 2 Link Up, 1000BASE-T Full Duplex; address 3 no link. Both IDs 0x001CC916. GPIO/debug state restored after the earlier MDIO test.
- Complete original backup archive: `../MRV308_full_backups_with_MCU_PicoSWD_20261202.zip`; historical dump paths `../dumps/mcu_pico_swd/`, `../dumps/external_spi/`, and verified FPGA SRAM restore SVF. Dumps now remain local under the board's Programming/Backups/original directory.

## Prepared design

- `dhcp_endpoint.v`: custom RTL DHCP client and UDP echo 8080, not functionally simulated yet at this checkpoint.
- `rtl/`: generated mrv308_ip.v plus 33 Ethernet/ARP/IPv4/UDP/MAC/FIFO dependencies.
- Alex Forencich verilog-ethernet/verilog-axis, with MIT notices preserved. Verilog-2001 selected for HqFPGA; the upstream move to taxi/SystemVerilog was not adopted here.
- Locally administered test MAC **02:4D:52:56:03:08**. Broadcast DHCP, UDP client 68/server 67; UDP echo 8080 after leasing. No TCP or ICMP echo in this design.
- Two RGMII RX paths and shared TX to both PHYs. With one cable, the client alternates RX ports on timeout. U6/U7-to-MDIO-2/3 mapping had not yet been separately confirmed.
- `pins.upc` uses traced nets only: clock E1 from U6 CLKOUT, RXC M1/M2, SPI SCK M6/MOSI L6/MISO N5. Port name clk_125mhz was provisional.
- `timing.sdc`: provisional 125 MHz clocks; full CDC constraints/timing still required.
- Verify/configure PHY RX/TX delay before loading; the read-only Pico firmware did not do that.
- Planned diagnostics: SPI mode 0, A5 command, 96-byte MRV3 status snapshot. No Pico FPGA /CS wire; delimit transactions with SCK-low gaps over 200 us. GP5 must keep external Flash /CS high; halt/reset MCU before Pico drives SPI.
- First hardware test was SRAM-only. Complete simulation/timing and verify no unknown board outputs are driven before loading.

## Checked work and blocker

Icarus 13.0 was downloaded from the official MSYS2 package into the working folder,
without system installation. Standalone dhcp_endpoint.v syntax compiled.
HqFPGA read all RTL, but **full synthesis stopped** at axis_async_fifo.v lines
328-329: indexed part-selects for disabled ID/DEST exceed m_axis[9:0]; HqFPGA checks
both conditional branches.

Next step was generate-if or safe shift/truncation replacements, also checking
axis_fifo, preserving MIT notices and documenting compatibility. Then simulate
OFFER/ACK, wrong XID, backpressure and UDP echo; finally synthesize/place/route/time.
No complete bitstream or new SVF existed at this point; build.log retained failures.

## Historical continuation location

The original scratch project was
`C:/Users/globi/.codex/visualizations/2026/12/02/01a23824-97ce-75f2-a308-6e13566906f5/mrv308_tools/dhcp_fpga`.
The saved investigation contains a minimal project and this note. `prepare_fpga.py`
regenerates rtl/; compatibility fixes must also be included there or regeneration
overwrites them.

HqFPGA is now expected under `Apps/HQFPGA/build/win_x64/bin/hqfpga.exe`.
Original command: `hqfpga.exe -cmd build.tcl -outdir <project-directory> -log build.log -lang eng`.
Saved Tcl scripts now derive their working directory from their own path.

The verified OpenOCD/DLL package is under Programming/SVF_OpenOCD_Test. Its default
run.ps1 loads a blank probe, not a read-only diagnosis. Fresh board power was
required for reliable ISC entry; an incorrect SVF can require another power cycle.

At this checkpoint, the instruction was to leave hardware unchanged until the user
resumed. Subsequent completed work is documented in the later report.
