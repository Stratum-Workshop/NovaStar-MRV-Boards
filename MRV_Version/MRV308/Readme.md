# NovaStar MRV308

The first investigated board in [NovaStar MRV Boards](../../Readme.md).
Main components: **SL2-12E-8F256C** FPGA, **GD32F330G8U6** MCU,
two **RTL8211FD** Ethernet PHYs and **GD25Q32** external SPI Flash.

| Directory | Contents |
|---|---|
| [Board Image](Board%20Image/) | Board and wiring photographs |
| [Pinout](Pinout/Readme.md) | Confirmed connections, BGA map and Pico wiring |
| [Programming](Programming/Readme.md) | SRAM loading, recovery and verified operating limits |
| [Tests](Tests/Readme.md) | DHCP/UDP example, Rebuild, simulations and hardware evidence |
| [Pico_Programmer](Pico_Programmer/Readme.md) | rebuild-6.2 service bridge and RAM diagnostic tools |
| [Datasheets](Datasheets/) | FPGA, MCU, PHY and board reference documents |

Latest verified milestone: **image `0x6B218499`, 2026-12-15**. Clean direct JTAG
loading passed, all 1125 configuration rows matched, `DONE=1`, the CPU booted
without restarts, and hostname/MAC-window checks passed. Full Rebuild network
acceptance remains open. See [AUDIT_STATUS.md](AUDIT_STATUS.md).

The separate DHCP/UDP design from 2026-12-03 obtained a router lease and exchanged
UDP packets on hardware. Those results apply to that image and do not automatically
qualify the current Rebuild design.

Verified JTAG conditions require direct Pico wiring and a halted GD32. Read
`Programming` before repeating hardware commands. COM port numbers and device
states in older reports describe the recorded session, not a permanent setup.
Original archives and dumps remain available locally. Repository organization moved
the existing files without creating another copy of the project tree.
