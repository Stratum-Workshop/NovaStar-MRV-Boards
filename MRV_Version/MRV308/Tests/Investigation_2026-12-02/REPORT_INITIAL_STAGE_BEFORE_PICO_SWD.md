# MRV308 investigation results, 2026-12-02

Historical first-stage report. Later direct MCU readout is documented in
[SWD_PICO_REPORT.md](SWD_PICO_REPORT.md). File paths below retain their original
session names; dumps now reside locally under `../../Programming/Backups/original`.

## Outcome

Two matching complete **4,194,304-byte** GD25Q32 external SPI Flash reads, two
matching FPGA configuration SRAM reads and original Pico Flash contents were saved.
Two factory FPGA packages and the MCU application package were extracted. A blank
FPGA image was loaded temporarily, then original SRAM rows were restored and fully
compared. Normal board restart finished with IDCODE `0x0C1307FD`, STATUS `0x00234180`,
and resumed MCU-FPGA/UART traffic.

**Internal GD32 Flash had not yet been read through SWD at this stage.** The MCU
file in external Flash is an application linked at **0x08000D00**. It lacks
0x08000000-0x08000CFF, option bytes, UID and MCU SRAM. It is not a full MCU backup
and must not be written at 0x08000000.

Diagnostic commands did not program/erase MCU Flash, external SPI Flash or FPGA
eFuse. Only FPGA SRAM changed, and only temporary RAM programs were loaded on Pico.
Factory firmware may maintain its own data at startup; absence of such internal
writes was not independently checked.

## Saved firmware and dumps

| File / region | Size | Verification and meaning |
|---|---:|---|
| `dumps/external_spi/external_spi_flash_read1.bin`, `external_spi_flash_read2.bin` | 4,194,304 each | Entire 0x000000-0x3FFFFF; two independent matching reads |
| `dumps/fpga_sram_isc_attempt.hex`, `fpga_sram_isc_repeat.hex` | 1125 rows each | Independent reads with a power cycle between them; every bit matched |
| `dumps/fpga_original_sram_1125x2376_lsbfirst.bin` | 334125 | 1125 x 2376 bits; 297 bytes per row, little-endian scan integer, byte bit 0 shifts first |
| `dumps/fpga_original_sram_restore_VERIFIED.svf` | About 2.2 MB | All SRAM rows restored/compared; 4553 commands, zero errors, DONE set |
| `dumps/pico_current_flash.bin` | 16,777,216 | `picotool save -a -v` address window, built-in verification OK; physical Flash capacity not independently established |

SHA-256 external Flash:
`01bf5f9a97ec14ca743f339b9cc7305a4a3415c7cb698959d1b5509861fe87c0`.
FPGA raw SRAM:
`d3bff90603ac7bc36e7a27c1e99576ec9f2110b0a5883293664c1f73e9eadf12`.
Original Pico dump:
`a2be386ddc872f4a349e1c3105cf6a646ea85a49ea093ef7863a6ad8cc3ffc6a`.
Full hashes: `SHA256SUMS.txt`; backup archive: `MRV308_original_backups_20261202.zip`.

SVF verification qualifies restoration of the **SRAM array**. Factory startup may
also initialize other registers/memories, so normal operation was additionally
restored by power cycling and booting the MCU from unchanged nonvolatile memory.
A raw SRAM dump is not a complete vendor boot container.

`fpga_sram_nonisc_attempt.hex` is an unsuccessful non-ISC read with only one nonzero
row and **is not a backup**. The earlier UNTESTED restore candidate remains as an
intermediate artifact; use VERIFIED within the documented verification limits.

## External Flash contents

| Package start | Payload start | Header length value | Signature |
|---|---|---:|---|
| 0x001000 | 0x001100 | 182203 | `2018.6.1 MRV308_FPGA_V4.5.2.1` |
| 0x081000 | 0x081100 | 182203 | `2018.6.1 MRV308_FPGA_V4.5.2.0` |
| 0x101000 | 0x101100 | 24452 | `2018.6.1 MRV308_MCU_V1.1.3.0` |

Each package has a 256-byte header; the first little-endian uint32 was interpreted
as payload length. Full Flash and sector ranges were preserved independently of
that interpretation. Vendor package checksums were not yet understood; repeated
readout and SHA-256 establish integrity of the saved files.

`dumps/extracted_firmware/` contains headers, payloads and combined packages. The
MCU's original rounded 24 KiB storage region was also saved; bytes beyond the
declared application length were not treated as application code.

FPGA headers report project `Rx600B`, architecture `SEALION`, device `sl2-12v-6f256`,
1125 rows, 2376 columns, 2,673,000 bits, `Readback: Off`, `Security: Off`, CRC 0x23F1,
and build dates 2018-06-01/2018-05-16. These are stored-file metadata, not a new
identification of the installed SL2-12E-8F256C. Both payloads and their post-sync
binary bodies differ. Two stored versions do not establish which the bootloader selects.

Occupied sector ranges: 0x001000-0x02DFFF, 0x081000-0x0ADFFF,
0x100000-0x107FFF, 0x10F000-0x10FFFF, 0x121000-0x12EFFF, 0x130000-0x1FFFFF.
0x200000-0x3FFFFF read as FF. Later-region purposes need separate analysis;
configuration, calibration tables and images are possibilities, not findings from
location alone. Sector statistics/strings: `analysis/external_flash/`.

## MCU application analysis

Application base 0x08000D00 was independently checked: reset vector 0x08000E71
points to a valid Reset_Handler at file offset 0x170, and handler 0x08000E8B points
to `B .` at offset 0x18A. Initial SP=0x20001508. Application range:
0x08000D00-0x08006C83.

Reset_Handler calls system initialization at 0x08004EC8, then runtime at 0x08000E5A.
Disassembly/peripheral literals were saved; 719 candidate BL references to 108
addresses were collected automatically. Linear disassembly includes data tables,
so not every displayed instruction is executable code. Listed routines were
manually checked. `MRV308_MCU_V1.1.3.0_application_analysis.elf` is an analysis
wrapper based at 0x08000D00, not the manufacturer's original ELF.

| Address | Established behavior |
|---|---|
| 0x08005134 | GPIOA PA9/PA10 and USART0 (0x40013800), BAUD 0x1A1, no parity; consistent with captured 115200 baud UART |
| 0x080066F0 | FPGA register read: five-byte `53 AH AL 00 FF` packet through SPI0/DMA; returns fifth received byte |
| 0x08006994 | FPGA write: 0x45 command, 16-bit AH/AL address and data block through SPI0/DMA |
| 0x08006AD4 | Single-byte write wrapper around 0x08006994 |
| 0x0800671A, 0x08006792 | GPIOA PA4 clear/set; confirms PA4 as FPGA SPI chip select |

Code and wiring identify two chip selects on shared SPI0: **PA4 / FPGA P8 selects
FPGA**, **PA15 / J6(5) selects Flash**. Power, ADC, GPIO, FPGA configuration and PHY
code are further investigation areas; original C/Verilog sources were not fully
reconstructed. Application byte 0xCC alone is not evidence of maximum MCU protection:
the identified call writes it to an FPGA register, not MCU option bytes.

Files: `analysis/MCU_application_analysis.json`, `MCU_annotated_disassembly.txt`,
`MCU_selected_routines.txt`, `MCU_literal_references.json`, `MCU_call_graph_edges.json`.

## J6, J11 and J12 connections

MCU pin names were checked specifically for **GD32F330Gx QFN28**. Paths came from
historical `RX708_3.fpgamap.json`; verification distinguishes live tests from prior
continuity measurements. Series resistors/dividers are not ideal shorted nets.

| Connector | Pico | MCU | FPGA / other connection | Result |
|---|---|---|---|---|
| J6(1) | GP8 | U5.1 BOOT0 | - | Usually low; BOOT0 identity from datasheet |
| J6(2) | Common GND | GND | - | Original continuity record |
| J6(3) | GP7 | U5.12 PA6 / SPI0_MISO | N5; Flash SO | JEDEC return and two full Flash reads verified |
| J6(4) | GP6 | U5.4 NRST | ST-Link NRST | Reliable GND jumper: multimeter 0 V, Pico low, traffic stops; high after release |
| J6(5) | GP5 | U5.23 PA15 | Flash /CS | Flash selection verified; high during factory FPGA traffic |
| J6(6) | GP4 | U5.19 PA9 / USART0_TX | N3 | 115200 baud 8N1 verified |
| J6(7) | GP3 | U5.13 PA7 / SPI0_MOSI | L6; Flash SI | Live FPGA commands and Flash readout verified |
| J6(8) | GP2 | U5.20 PA10 / USART0_RX | L4 | High in steady windows; no active MCU requests sent |
| J6(9) | GP1 | U5.11 PA5 / SPI0_SCK | M6; Flash SCK | Shared SPI verified, about 24 MHz in factory operation |
| J6(10) | GP0 through level shifter | U5.8 PA2 / ADC_IN2 through divider | Supply about 4.5 V in original measurements | Stable logic high at Pico; not a direct analog voltage reading |
| J11(2) | GP9 | U5.18 PA8 | - | High in captured windows; sensor protocol unknown |
| J12(2) | **GP28**, user correction | U5.14 PB0 / ADC_IN8 | - | GPIO28, not GPIO29; Pico ADC readings invalid because of ERR/ERR_STICKY |

U5.10 PA4 connects to FPGA P8, without a separate Pico wire. U5.2 PF0 connects to
H2/DATA0; U5.3 PF1 to H5/nCONFIG. U5.25 PB4 connects to H1/DCLK and both PHY MDCs;
U5.26 PB5 to both PHYRSTBs; U5.28 PB7 to both MDIOs. PHY identities were provisional
before PF025 identification. Corrected Pico wiring: `RP2040_PINOUT_actual_2026-12-02.txt`.
Original user files were not automatically rewritten in that session.

## Live MCU-FPGA traffic

GP0-9/GP28 were sampled passively without pulls. Fast SPI used PIO `IN PINS,8` plus
DMA: 131072 eight-bit samples at 125 MHz, approximately 1049 us per window as
calculated. Five windows yielded **821 complete 40-bit packets**. Period-derived
SCK was about **24.025 MHz**, relative to the Pico oscillator, not calibrated metrology.

MOSI `53 00 00 00 FF` appeared 639 times, `53 00 01 00 FF` 90 times, and
`53 00 02 00 FF` 92 times. Function 0x080066F0 confirms register 0/1/2 reads.
PA4/NSS was not captured; packet boundaries use SCK gaps. GP5 Flash /CS was inactive
throughout, identifying FPGA rather than Flash traffic.

MISO interpretation depends on sampling phase. A one-sample (8 ns) shift gives
much steadier responses. Both interpretations were saved; response-register
semantics were not assigned without further analysis. Raw BIN/VCD permit review.
Files: `analysis/spi_transactions.csv`, `spi_decode_summary.json`, `pico_packed125M/`.

## MCU UART

GP4 / J6(6) / PA9: **115200 baud, 8 data bits, no parity, 1 stop bit**, idle high.
Three 38-byte packets decoded without stop-bit errors. Example:

```text
55 AA 03 20 11 AF 43 80 00 00 00 00 5F 84 11 00
00 00 00 01 01 00 00 00 00 00 00 00 00 00 00 00
00 00 00 00 9C 02
```

All three confirm sync 55 AA, byte 03, payload length 20h (32), 32 payload bytes,
then a little-endian uint16 **sum of bytes from index 2 through the final payload
byte, excluding sync**. The example sum is 668=0x029C; two other packets changed one
byte and its sum. Payload meanings such as temperature/voltage remain unknown.
Packets occur about every 3 s. Timing/decoding: `analysis/final_factory_boot_uart/`.

## Ethernet, output buffers and remaining board

The JSON has 28 components, 79 active `confirmed` connections and 3 excluded archived
connections. Exports: `connections.csv`, `connectivity_paths.md`, `map_summary.json`,
`fpga_measured_connections_with_package.csv`. The inherited `confirmed` flag does
not mean all 79 were remeasured during this session.

U6/U7 strongly match RTL8211FD RGMII: RXD0=25, RXD1=24, RXD2=23, RXD3=22,
RXCTL=26, RXC=27; TXD0=18, TXD1=17, TXD2=16, TXD3=15, TXCTL=19, TXC=20;
MDC=13, MDIO=14, PHYRSTB=12. U6 CLKOUT35 -> FPGA E1/PCLK1 was additionally traced.
This is strong interface evidence, but **PF025 had not yet been identified by PHY
ID readout**. Both PHYs share MCU control lines.

Nine FPGA output-buffer connections were traced: D3/A3/B3/A4 -> U15.12/13/14/15;
B4/A5/B5/A6/B6 -> U25.14/15/16/17/18. U15.19 is marked GND, consistent with an
always-enabled 74HC245 /OE if part identity/orientation is correct. Complete HUB75
mapping remains unavailable; arbitrary test outputs were not assigned to unknown
balls. SDRAM M12L64322A, Ethernet transmission and all HUB75 outputs were not
functionally tested at this stage.

The official MRV308 specification describes eight HUB75 connectors and up to
256x256 pixels. J9(2)'s approximately 3 s toggling is consistent with the described
Ethernet status indicator, not a network test. The map routes it to FPGA A2 through
R24; button/LED paths also reach A2 through their own resistors and must not be
collapsed into a direct short.

## Discrepancies in supplied material

1. RP2040_PINOUT.txt: user corrected GPIO29 to **GPIO28**. NRST was temporarily disconnected from Pico, then GP6 was restored in parallel with NRST.
2. The markings list calls Flash U3 and U26 a 74HC245; the JSON instead has **U26=25Q32CSIG**, U3=74HC245. The four SPI lines/JEDEC response were electrically verified, but silkscreen designators still need reconciliation. The original JSON was not renumbered.
3. U24 is 74HC244 in JSON, 74HC245 in the markings list. This affects direction/enable behavior and needs a marking check.
4. Old PinNotes U5.21->J11, U5.17->ADC, U5.16->J12 conflict with QFN28/new active connections: U5.21=SWDIO, U5.17=VDD, U5.16=VSS; J11(2)=U5.18, J12(2)=U5.14. Archived U5.29/30/32 cannot exist on QFN28.
5. U36/U37 have six pins in JSON although their notes say five-pin package. TLV62565 was not confirmed in this session.
6. SL2-12E-8F256C_pinout.html includes **another development board's** DG02001 peripheral labels (JH1/JH2/JH3, W25Q16, HY57V283220 etc.). Only package/ball properties were used for MRV308, not those net labels.
7. The old GP10-13 Pico observer does not match the current wiring. The current original Pico dump contains **SpectraPico 1.3.0**, not the earlier Q4E16V8.6; backup files differ too.
8. Pico ADC 4095 was rejected: ADC_CS=0x2701 has ERR/ERR_STICKY, so it is not a valid J12 voltage measurement. Original multimeter readings remain a separate source.
9. The board photograph shows `RX708` silkscreen, consistent with the connection-map name; external Flash directly contains MRV308 signatures. PCB identity and commercial board model are separate identifiers.

## ST-Link / SWD and protection

ST-Link V2 was detected with firmware V2J37S7 and adapter supply readings around
3.12-3.16 V. Tests included normal connection, low SWD rates, connect-under-reset,
both DIO/CLK orders, a generic Cortex-M target without an STM32 database and direct
standard ST-Link USB handshake. No GD32 DP/core/memory read succeeded; direct
ENTER_SWD returned 09 00.

ST-Link NRST control returned 80 00, but Pico initially did not observe NRST going
low. A manual NRST-GND jumper was verified by multimeter and then Pico, and traffic
stopped; SWD still failed. High protection and physical SWD/adapter faults were not
distinguished. **No protection level was diagnosed without reading option bytes**;
no protection removal was attempted.

The GigaDevice manual describes debug-read restrictions and destructive or
irreversible consequences of changing protection levels. This explains why unlock
was not used; it does not diagnose this board's state.

## Repetition and logging

Cable: USB-Blaster 09FB:6001. Testing used the isolated
`SVF_OpenOCD_Test/bin/openocd.exe` with libftdi-to-Altera D2XX bridge. The latency-timer
warning appears in successful runs too; actual TDO comparison, DONE and exit code
establish success.

The original relative run.cfg path first produced SVF help output. An absolute
forward-slash path through MRV308_SVF fixed it. On failure, the old wrapper performs
ISC DISABLE, so the next attempt needs a fresh board power cycle. Do not insert
arbitrary ISC enter/exit operations before a verified full load. The early idea
that held MCU reset itself forbade JTAG loading was disproved: the complete SRAM
sequence also succeeded with NRST=0.

`tools/fpga_readback_safe.cfg` additionally checks DONE, CONTROL and a new output
path; it was code-reviewed, not separately hardware-run. The hardware-executed
read sequence is `tools/fpga_readback_isc.cfg` and its two read logs. All commands
and Pico sources were saved. RAM USB serial: EEEEEEEEEEEEEEEE; rediscover COM ports.

Final historical state: factory board restart; user removed NRST-GND jumper and
returned NRST to ST-Link; FPGA booted from the factory source. Pico remained a
**passive RAM observer**. A Pico power cycle restarts saved SpectraPico from Flash;
reload the RAM observer before further measurements.

## Sources and limits

Primary sources: supplied TXT/JSON, photographs, earlier SVF report and local
component PDFs. Extracted PDF text and checked QFN28 figures remain locally under
`analysis/datasheets/` and `analysis/GD32_datasheet_page_*.png`.

Additional primary references: [GD32F3x0 User Manual](https://www.gd32mcu.com/data/documents/userManual/GD32F3x0_User_Manual_Rev2.8.pdf),
[Hardware Development Guide](https://www.gd32mcu.com/data/documents/applicationNote/AN057%20%20GD32F3x0%20Hardware%20Development%20Guide_Rev1.2.pdf),
[GD25Q32C datasheet](https://download.gigadevice.com/Datasheet/DS-00088-GD25Q32C-Rev4.1.pdf),
[OpenOCD ST-Link USB source](https://github.com/openocd-org/openocd/blob/master/src/jtag/drivers/stlink_usb.c).

Not yet obtained at this stage: full direct internal MCU/bootloader/option-byte
dump, exact PF025 PHY IDs, complete HUB75/SDRAM netlists, factory FPGA HDL source
or complete register semantics. Saved binaries and reproducible measurements
provide the basis for those later tasks.
