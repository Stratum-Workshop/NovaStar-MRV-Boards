# MRV308: direct MCU readout through Pico SWD

## Result

Pico SWD works with **GP10 -> U5.21 / PA13 / SWDIO** and
**GP11 -> U5.22 / PA14 / SWCLK**. Reversed wiring was tested at 10/100 kHz in
normal and under-reset conditions: ACK=0, no valid ID. The user fully disconnected ST-Link.

**All GD32F330G8U6 internal Flash was read: 0x08000000-0x0800FFFF, 65536 bytes.
Two independent reads matched byte for byte.** The previously missing resident
bootloader was saved. MCU Flash was not erased/reprogrammed and protection was unchanged.

Historical dump directory: `dumps/mcu_pico_swd/`; current local location:
`../../Programming/Backups/original/mcu_pico_swd/`.

| File | Contents |
|---|---|
| `GD32F330G8U6_internal_flash_08000000_64KiB_read1.bin` | Complete direct MCU dump |
| `GD32F330G8U6_internal_flash_08000000_64KiB_read2.bin` | Independent repeat read |
| `GD32F330G8U6_internal_flash_08000000_64KiB.hex` | Same bytes in addressed Intel HEX, starting 0x08000000 |
| `MCU_resident_bootloader_08000000_0D00.bin` | Initial 3328 bytes before the application |
| `MCU_application_08000D00_confirmed_internal.bin` | 24452-byte application extracted from the direct dump |
| `option_bytes_1FFFF800.bin` | 16 option bytes |
| `system_rom_1FFFEC00_read1.bin`, `system_rom_1FFFEC00_read2.bin` | Two matching 3072-byte factory system-ROM/information reads |
| `live_sram_20000000.bin` | 8192-byte live SRAM snapshot after reset testing; mutable RAM, not a programming image |
| `MCU_backup_verified.json` | Hashes, comparisons, memory sizes, identifiers and protection state |

Complete internal MCU dump SHA-256:
`6850a8268442c693662cfc095342ca658df075f386da4674c356c5189ad03c33`.
Resident bootloader SHA-256:
`ff5521f60cebd068209824427cfd4af43454b12626e5dc11700c63142b4db5af`.

The full archive **MRV308_full_backups_with_MCU_PicoSWD_20261202.zip** combines
previous FPGA/external-Flash/Pico backups with these direct MCU dumps. ZIP contents
and every member's SHA-256 were verified. The older first-stage archive remains separate.

## Identification and protection state

| Readout | Value |
|---|---|
| ARM SW-DP ID | 0x2BA01477 |
| AHB-AP ID | 0x24770011 |
| Cortex CPUID | 0x410FC241 |
| DBG_ID at 0xE0042000 | 0x17040410 |
| FMC_PID | 0x47384733 |
| Memory density at 0x1FFFF7E0 | 0x00080040: 64 KiB Flash, 8 KiB SRAM |
| UID96, words in ascending address order | 32375B0D 01183338 36303736 |
| First option-byte word | 0xFFFF5AA5: SPC=A5, complement=5A |
| FMC_OBSTAT | 0xFFFFFF00: PLEVEL=0, OBERR=0 |

**Read protection was disabled**, established from actual option bytes/FMC_OBSTAT
and successful full direct readout. The [GigaDevice manual](https://www.gd32mcu.com/data/documents/userManual/GD32F3x0_User_Manual_Rev3.2.pdf)
identifies SPC=A5 as unprotected. No protection removal was needed. Earlier ST-Link
failure did not prove MCU protection; its exact wiring/adapter cause was not isolated.

Preliminary address 0x40015800 gave no useful ID. This device's DBG_ID was read at
0xE0042000. Valid memory density came from 0x1FFFF7E0, not alternative 0x1FFFF7CC.

## Match to the previously extracted application

Direct range **0x08000D00-0x08006C83** matched external-Flash payload
MRV308_MCU_V1.1.3.0 completely: 24452 bytes, SHA-256
`6a7b789ac2663af66a2508d7ca3a872b898e69664f33fd31ed8b90560bc436d4`.

Bootloader MSP=0x20000A18, reset vector=0x08000025. Application MSP=0x20001508,
reset vector=0x08000E71. Ordinary cold startup returned **VTOR=0x08000D00**, using
the application's vector table and confirming the application base/boundary.
Bootloader disassembly is available locally as
`analysis/MCU_resident_bootloader_disassembly.txt`.

The application alone must still not replace the complete dump at 0x08000000.
Full main Flash now has a dedicated BIN and addressed HEX. Option bytes remain a
separate file rather than being combined into an arbitrary programming image.

## Resident bootloader findings

Bootloader code/padding ends at **0x08000BFF**. The next 256 bytes,
**0x08000C00-0x08000CFF**, are the application-package header; vectors begin at
0x08000D00. `MCU_resident_bootloader_08000000_0D00.bin` includes both code and header.

The **24708-byte header-plus-application package** matched completely between
internal 0x08000C00 and external offset 0x101000. Functions 0x080004C4/0x08000560
implement the same additive validation for both copies:

```text
checksum = (0x5555 + sum of all 256 header bytes and all application bytes) & 0xFFFF
```

Both dumps produce **0xD727**, matching the stored sum. Internal markers:
0x0800F800=0x0F1E2D3C, 0x0800FFFC=0x4B5A6978; checksum at 0x0800F804.
External equivalents: 0x100000, 0x10FFFC, 0x100004. Both copies pass this validation.

Disassembly of 0x08000470 indicates normal startup uses a valid internal copy,
repairing an invalid copy from the other. A branch with SWRSTF set prefers the
external copy and transfers it into internal Flash. SWRSTF is RCU_RSTSCK bit 28,
checked against GigaDevice manual section 4.3.10.

Both copy directions are present: 0x08000314 external-to-internal,
0x080001E0 internal-to-external. This follows code/addresses/SPI commands; erase
and recovery branches were not deliberately run. Replacing only application bytes
must account for header, checksum, markers and the external backup, otherwise
factory code may reject the image or restore the previous application. The full
direct dump preserves all these regions.

Machine-readable findings/functions: `analysis/MCU_resident_bootloader_analysis.json`;
reproducible calculation: `analyze_resident_bootloader.py` in the SWD tools directory.

## Verified SWD variants

GP10 DIO / GP11 CLK gave repeatable IDs and valid parity at configured **1, 10,
100, 500 and 1000 kHz**. Actual software-GPIO rates are slightly lower. Verified:
normal SWD line reset, JTAG-to-SWD E79E, access while NRST is held, and reading
immediately after NRST release.

Three reversed-wiring combinations returned ACK=0/no valid ID: E79E at 100/10 kHz,
and line reset at 100 kHz under NRST. Correct wiring returned three identical
DPIDRs with valid parity; further wrong-wiring permutations were unnecessary.

NRST used existing **GP6 -> J6(4)/U5.4**, open-drain only: output LOW or input
without pulls. Logs show NRST high before reset and low while held. Every attempt
released reset afterward. No DHCSR writes were used to halt the core.

The Pico program reads memory and performs only required SW-DP/AHB-AP setup writes
(ABORT, CTRL/STAT, SELECT, CSW, TAR). **Its interface has no MCU address-space,
Flash or option-byte write commands.** MCU firmware was not replaced for readout.

Detailed records: `logs/swd_pico_basic.txt`, `logs/swd_pico_details.txt`,
`analysis/swd_pico_basic/results.json`, original
`dumps/mcu_pico_swd/pin_tests_and_registers.json`.

## Additional pin-function confirmation

After normal cold boot, GPIOA/B/F, RCU, SPI0 and USART0 were read. Results:
`analysis/swd_pico_steady_state/registers.json`, `gpio_decoded.json`,
`gpio_pinout_with_mcu_pins.csv`.

| MCU pin | Running application configuration | Connection |
|---|---|---|
| PA2 / U5.8 | Analog, no pull | Supply sense through J6(10) divider |
| PA4 / U5.10 | Output, pull-up | FPGA /CS, ball P8 |
| PA5/PA6/PA7 / U5.11/12/13 | AF0, pull-up | Shared SPI0 SCK/MISO/MOSI for FPGA and Flash |
| PA8 / U5.18 | Input, no pull | J11(2); sensor protocol unknown |
| PA9/PA10 / U5.19/20 | AF1, no pull | USART0 TX/RX on J6(6)/J6(8) |
| PA13/PA14 / U5.21/22 | AF0; pull-up / pull-down | SWDIO/SWCLK |
| PA15 / U5.23 | Output, pull-up | External SPI Flash /CS, J6(5) |
| PB0 / U5.14 | **Input, no pull** | J12(2), digital in this snapshot despite ADC_IN8 capability |
| PB1 / U5.15 | Analog, no pull | Consistent with original RT1-node continuity |
| PB3 / U5.24 | Output, pull-up, latch=0 | Flash /WP in connection map |
| PB4 / U5.25 | Output, pull-up | Shared FPGA DCLK / PHY MDC |
| PB5 / U5.26 | Input, pull-down | Not an active MCU output in this snapshot; mapped to both PHYRSTBs |
| PB7 / U5.28 | Input, no pull | Shared MDIO |
| PF0/PF1 / U5.2/3 | Output, pull-up | FPGA DATA0 / nCONFIG |

SPI0_CTL0=0x00000347: enabled master, 8-bit frames, CPOL=1/CPHA=1 (mode 3), divider 2.
USART0 BAUD=0x1A1, CTL0=0x0D, CTL1=0, CTL2=0: consistent with captured 115200 baud
8N1. Registers were read sequentially while MCU ran, so ISTAT/OCTL words are not
an atomic snapshot; FPGA /CS continues toggling.

The first post-reset-test snapshot was still in the bootloader (VTOR=0, some
peripheral clocks off) and is unsuitable as application configuration. The table
uses a separate ordinary-startup snapshot with VTOR=0x08000D00.

## End state and repetition

The MCU runs normally from unchanged Flash; ST-Link is disconnected. Pico contains
temporary **RAM-only mrv308_swd_probe.elf**, not the earlier GPIO observer. The last
operation released GP10/11/NRST as inputs; GP0-9/GP28 also remain inputs until a
new SWD/reset request.

Sources, ELF/UF2 and clients were saved. CMake forces PICO_NO_FLASH=1; all 363 UF2
blocks were checked to lie in SRAM 0x20000000-0x20016AFF. Pico Flash was unchanged.
Restarting Pico returns to saved SpectraPico; reload the RAM probe for SWD.

Current instructions: [SWD tools README](../../Pico_Programmer/diagnostics/swd_pico/README.md).
Rediscover COM ports using USB serial EEEEEEEEEEEEEEEE.

Protocol references: [ARM CMSIS-DAP SW_DP.c](https://github.com/ARM-software/CMSIS_5/blob/develop/CMSIS/DAP/Firmware/Source/SW_DP.c),
[pyOCD SWJ sequences](https://github.com/pyocd/pyOCD/blob/main/pyocd/probe/swj.py).
Successful reading used a minimal custom RAM program, without ST-Link drivers or
an STM32 device database.
