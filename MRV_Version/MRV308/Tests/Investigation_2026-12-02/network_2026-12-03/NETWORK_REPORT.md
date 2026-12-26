# MRV308 Ethernet check, 2026-12-03

**The first RJ port's physical connection works.** Two PHYs were found on shared
MDIO: address 2 Link Up, negotiation complete, 1000BASE-T Full Duplex; address 3
Link Down. The user had connected only the first RJ to the router/switch, so that
wiring and PHY status associate address 2 with the first port. No cable-swap test
was performed. This precedes the later standalone DHCP/UDP verification.

## Measured values

Both PHYs returned PHYID1=0x001C, PHYID2=0xC916: **PHY ID 0x001CC916**. The
[Linux driver](https://github.com/torvalds/linux/blob/master/drivers/net/phy/realtek/realtek_main.c)
assigns this to the RTL8211F family. Actual MDIO therefore identifies PF025's family,
but not an exact package/suffix variant.

| Register | PHY 2, connected | PHY 3, no cable |
|---|---:|---:|
| BMCR, 0 | 0x1040 | 0x1040 |
| BMSR, 1, two reads | 0x79AD / 0x79AD | 0x7989 / 0x7989 |
| PHYID1 / PHYID2 | 0x001C / 0xC916 | 0x001C / 0xC916 |
| ANAR, 4 | 0x01E1 | 0x01E1 |
| ANLPAR, 5 | 0xCDE1 | 0x0000 |
| ANER, 6 | 0x006D | 0x0064 |
| GBCR, 9 | 0x0200 | 0x0200 |
| GBSR, 10 | 0x7800 | 0x0000 |
| GBESR, 15 | 0x2000 | 0x2000 |
| Current page, 31 | 0x0A42 | 0x0A42 |

PHY 2 BMSR: link=1, negotiation complete=1, remote fault=0, jabber=0. GBSR shows
local/remote receiver OK, negotiated MASTER, partner 1000BASE-T Full Duplex.
Local GBCR=0x0200 advertises the same mode, confirming a gigabit full-duplex link.
Idle Error Count, the low eight GBSR bits, was zero at read time; this is not a
sustained-load result. BMSR was read twice because link state is latched.

Register 26 additionally returned 0x382E/0x1002, consistent with port states, but
the page remained 0x0A42; the datasheet's PHYSR page 0x0A43 was not selected.
Conclusions use standard BMSR/GBCR/GBSR. Address 0 also replied but is not counted
as a third PHY because this family handles address 0 specially. MCU code configures
addresses 2/3, with calls visible from 0x08002154.

Register reference: RTL8211FD.pdf sections 8.3.2 and 8.3.10-11. Packet traffic,
throughput, image delivery and NovaStar protocol operation were not tested here.

## Readout method

No additional wires: GP10/11 -> MCU SWD -> temporary **PB4/MDC, PB7/MDIO** control.
Valid IDs/status corroborate these continuity-map lines. MDIO was open-drain,
Clause 22 Read only; PHY page/configuration registers were not written.

The MCU paused for 4.771 s in the preliminary probe and 7.791 s in the corrected
full scan. DBG_CTL0 was saved, FWDGT/WWDGT freeze enabled while halted, then restored.
Only GPIOB/debug registers changed temporarily. MCU Flash, option bytes and SRAM
were not written; FPGA configuration did not change. Cleanup reported
gpio_restored=true, core_running=true, debug_restored=true, cleanup_ok=true.
A separate read confirmed prior GPIOB, DBG_CTL0=0, VTOR=0x08000D00 and no core halt/
debug enable.

The probe ran only in Pico RAM. After testing, the original read-only SWD 1.0 probe
was restored and its signals released as inputs. Original Pico Flash was unchanged.

The first `mdio_scan_01.jsonl` has a one-bit data shift from an extra turnaround
clock and is excluded from conclusions. Timing was corrected against
[Linux MDIO bitbang](https://github.com/torvalds/linux/blob/master/drivers/net/mdio/mdio-bitbang.c).
**mdio_scan_02_corrected.jsonl** contains valid repeat IDs and MCU restoration.
First-log `memory_arguments` errors came from reads after automatic SWD release;
the corrected scan reconnects and all control reads succeed.

`network_probe.c` permits internal writes only to an explicit GPIOB/DBG_CTL0/DHCSR
list, not arbitrary memory commands. `target_memory_write_supported=false` describes
that missing interface command; the MDIO test still temporarily writes those named
registers. Freeze bits were checked against vendor
[gd32f3x0_dbg.h](https://raw.githubusercontent.com/CommunityGD32Cores/GD32Firmware/main/GD32F3x0/GD32F3x0_standard_peripheral/Include/gd32f3x0_dbg.h).

## Why the router did not list the board

Link Up establishes Ethernet electrical negotiation, not a DHCP lease or router
IP-client entry. Only the physical level was verified in this test; board IP/DHCP/
MAC were not established here. The specification's direct-PC mode without a sending
card is not disproved by absence of a DHCP entry.

The PC had Ethernet 2 / Intel I211, 192.168.1.32, 1 Gbit/s link, and AmneziaVPN.
For **192.168.1.0/24**, VPN metrics were 0+5=5, physical Ethernet 256+25=281.
Equal-prefix routing therefore sent ordinary IP probes through VPN. MDIO results
are independent of these routes. Routing was unchanged.

No raw packet capture was obtained: PktMon's driver was stopped and starting it
returned Windows Access Denied (5). Npcap/WinPcap was not found in checked system
locations. This is a Windows permission failure, not a board response or proof of
no outgoing traffic. An ordinary switch also does not mirror all other unicast
traffic to the PC.

The next protocol test requires capture on the physical NIC with administrator
rights or NovaLCT using the physical adapter. A free second PC NIC could directly
connect the board while preserving the access/VPN interface. These are subsequent
steps, not completed image-delivery tests.

## Files

- `mdio_scan_02_corrected.jsonl`: scan and PHY registers.
- `network_result.json`: decoded values.
- `final_readonly_state.json`: MCU/Pico restoration check.
- `host_network_environment.json`: relevant adapters/routes only.
- `network_probe.c`, local ELF/UF2: temporary probe.
- `CMakeLists.txt`, `run_network_probe.py`, `network_readonly_finish.py`: build/run tools.
- `SHA256SUMS.txt`: original stage checksums.
