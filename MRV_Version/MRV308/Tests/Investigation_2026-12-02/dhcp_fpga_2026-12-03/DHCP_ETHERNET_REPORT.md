# MRV308 DHCP and Ethernet/IP: hardware verified 2026-12-03

> Corrected PHY mode for this image: TX D08:11=0109 and **RX D08:15=0011**.
> Writing 0019 stopped reception despite Link Up. The earlier RX=0019 note was
> superseded by actual register reads and the A/B test described below.

The first RJ obtained **192.168.1.60/24** from DHCP server **192.168.1.1**,
gateway 192.168.1.1, test MAC **02:4D:52:56:03:08**, lease **25200 s (7 h)**.

After the user confirmed the VPN exception, PC **192.168.1.32 -> 192.168.1.60:8080/UDP**
exchanged **15/15** random payloads of 1, 16, 64, 256 and 512 bytes, matching on the
first attempt. RTT 0.089-0.422 ms. FPGA UDP RX/TX counters rose from 0 to 15; FCS
errors did not increase. Result: `hardware_udp_exchange.json`.

A fresh read-only Keenetic Start KN-1111 query through WEB Combiner with the user's
token at 2026-12-03 13:19:41 Moscow time listed 192.168.1.60 / 02:4d:52:56:03:08
as Online, Wired, Home, registered=false. It appeared by MAC without a hostname,
among unregistered devices. Router settings were unchanged. Evidence:
`router_board_presence.json`; the token was not saved in investigation files.

## FPGA functionality

DHCP DISCOVER/OFFER/REQUEST/ACK, ARP, IPv4, UDP and echo 8080 are RTL. Pico does
not process Ethernet/IP; it provides USB-SPI/SWD diagnostics and MDIO through the
halted GD32's GPIO. MCU Flash, external SPI Flash and Pico Flash were not written.

The MAC is locally administered for this test, not an established factory MAC.
First port is RGMII0/U6 / MDIO 2; MDIO 3 is the second PHY. PHY2-to-RX0 mapping was
checked by internal PHY loopback. A43:1A=382C indicates Link Up, 1000BASE-T Full
Duplex. Switches may lie between router and board; gigabit negotiation describes
the board's immediate physical neighbor.

E1 receives **25 MHz**, despite the old `clk_125mhz` port name. The HqFPGA-generated
SL2-12E PLL has VCO=375 MHz and supplies MAC 125 MHz; the IP stack runs at 62.5 MHz.
PHY CLKOUT remains 25 MHz.

Delay settings must be checked/applied **after the last MCU/PHY reset**, with MCU
halted and test FPGA loaded. During testing TX reverted to 0009; rewriting 0109
allowed DHCP ACK. A setting applied before reset does not establish final mode.
The original text recorded RX=0019; the verified corrected value is 0011.

## Checks and saved images

- `full_sim_result.txt`, `tb_full.sv`: full RGMII/MAC/FIFO/IP/UDP/DHCP/ARP/SPI simulation, bad-FCS drop and byte-exact RX/TX SPI capture.
- `tb_endpoint.sv`: DHCP, wrong XID/server, backpressure, lease expiry and UDP echo.
- `full_sim_packets.py`: independent Ethernet FCS, IPv4 checksums, DISCOVER/REQUEST, ARP reply and UDP payload checks.
- `hardware_capture_tx_20261203_130701.bin`: actual GMII frame with preamble/FCS; decoder confirmed FCS and IPv4 checksum.
- `offer_trigger_20261203_130818.bin`: real OFFER from 192.168.1.1 for 192.168.1.60, with correct IPv4/UDP checksums.
- `hardware_request_loopback.bin`: real REQUEST through PHY PCS loopback, option 50=192.168.1.60 and 54=192.168.1.1. Loopback was disabled and BMCR restored to 1040.
- `hardware_bridge.jsonl`: preparation, MDIO and counters. Six FCS errors accumulated while switching PHY test modes; none were added by the final 15 UDP packets.
- `hardware_fpga_program_02.log`: **4553 commands, zero errors; all 1125 SRAM rows read/compared; DONE checked**.
- `mrv308_ip_sram_verified_sequence.svf`: verified SRAM test sequence; paired build outputs mrv308_ip.bit/mrv308_ip_sram_rows.bin; hashes/settings in prepared_image.json.

HqFPGA: 7968/12032 LE (66%), 9 EBR, 1 PLL. Post-route internal STA: setup WNS
**755 ps**, hold WNS **80 ps**. A generated_clock chain crashed HqFPGA ta_path(507);
working SDC uses explicit fixed-frequency roots. External RGMII input/output delays
are incomplete: this is a working hardware test, not full board timing signoff.

## End-of-session hardware state

At report time FPGA ran the temporary SRAM image at 192.168.1.60. Pico was **RAM
bridge-4.0**, GP1=SCK, GP3=MOSI, GP7=MISO, GP5 holding external Flash /CS high.
GD32 was halted on its first post-reset instruction, **NRST high**; DEMCR/C_DEBUGEN
and GPIO/RCU provided MDIO access. Do not repeat prepare during an active session.
State was saved in hardware_state.json.

Keeping this test running required board/Pico power. It does not autoboot after
power loss because Flash was unchanged. This client has no early T1/T2 renewal;
it restarts address acquisition after expiry. UDP echo supports 1-512-byte payloads.
ICMP/ping and TCP are outside this test.

## Reproduction

The saved directory contains rtl/, generators, minimal MIT-licensed upstream trees,
Pico sources/artifacts and tests. HqFPGA/Pico SDK/tools are separate installations.
Build Tcl scripts use their saved project location.

1. Release an existing session with `bridge_host.py release`, then fully power-cycle MRV308 for normal factory MCU/PHY startup and fresh ISC state.
2. If Pico RAM was lost, enter USB boot and use picotool `load -v -x` with the local mrv308_ip_bridge.elf RAM image; Pico Flash remains unchanged.
3. `bridge_host.py halt` halts at reset, safely hands SPI to Pico and enables MDIO. `bridge_host.py phy --reg 2` should return 001c on PHY2.
4. Set MRV308_SVF to the absolute verified-sequence SVF path; use the isolated OpenOCD/run.cfg under the board's Programming/SVF_OpenOCD_Test directory. Require SRAM_FULL_READBACK_AND_DONE_PASSED. Default run.ps1 loads a different blank probe.
5. After the last reset/load, set/read both PHYs to TX D08:11=0109 and RX D08:15=0011. Example: `bridge_host.py phy --phy 2 --page d08 --reg 11 --value 0109`, with corresponding commands for the other register/PHY. Read A43:19; CLKOUT must be 25 MHz.
6. `bridge_host.py watch --seconds 60` saves the actual lease to leased_address.json. If the IP changes, update the VPN exception first. After user confirmation, run `udp_exchange.py --whitelist-confirmed`; this saved script expects 192.168.1.60.

Serial Python commands used E:/Thonny/python.exe -X utf8 with pyserial. USB-Blaster
used the verified board OpenOCD package and its DLLs.

## Factory recovery

Run `bridge_host.py release` to release SPI/NRST, clear vector catch and MCU debug
halt; then **fully power-cycle MRV308**. Factory MCU/FPGA load from unchanged Flash.
Original MCU/external-Flash/FPGA backups and verified restore SVF remain local in
Programming/Backups/original. The original complete backup archive is unchanged.
[PAUSED.md](PAUSED.md) is the earlier checkpoint, not this completed session's status.

## PHY correction after preliminary telemetry

Actual reads and an A/B test on 2026-12-03 established **TX=0109/RX=0011** on both
PHYs for this image. 0019 retained Link Up but stopped RX/UDP. Restoring 0011
restored reception; after returning to RAM bridge-4.0, 15/15 control messages passed.
This supersedes the earlier RX=0019 claim; reproduction step 5 is corrected.
MRV308_DHCP_FPGA_verified_20261203.zip remains unchanged as historical evidence;
apply this correction when reproducing it.

GD32 ADC measurements and correlation with 1033/1033 echoes are in
[Preliminary_Telemetry_Report.md](../telemetry_2026-12-03/Preliminary_Telemetry_Report.md)
and adjacent raw logs. All temporary ADC/GPIO/clock settings were restored.
Persistent Flash was not written and the FPGA image was unchanged.
