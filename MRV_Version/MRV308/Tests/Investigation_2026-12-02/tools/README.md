# Repeating diagnostics

Historical procedures and limits are retained below. Current layout and loading
instructions are in [Programming](../../../Programming/Readme.md). Original dumps
remain local under the board's `Programming/Backups/original` directory.

Hardware-executed FPGA readout used `fpga_readback_isc.cfg` and
`../logs/fpga_readback_isc*.txt`, after fresh MRV308 power-on. It does not erase or
program firmware. `fpga_readback_safe.cfg` adds status/new-output-file checks;
that variant was reviewed but not separately hardware-run.

Use absolute forward-slash paths for SVF/OpenOCD. The original OpenOCD wrapper
performs ISC DISABLE after an SVF failure, requiring another board power cycle
before ISC entry. Default run.ps1 programs the blank test image, not a diagnosis.

The original read-only command used MRV308_READBACK_OUT for a new HEX file and
the isolated OpenOCD executable with fpga_readback_safe.cfg. In the current tree,
resolve both paths through the board's Programming and Tests directories rather
than using historical absolute PC paths.

Pico diagnostic sources now live under
[Pico_Programmer/diagnostics/pico](../../../Pico_Programmer/diagnostics/pico/).
CMake forces PICO_NO_FLASH=1; all supplied UF2 blocks were checked against RP2040
SRAM. The tested toolchain was Pico SDK 2.3.0, GNU Arm 15.2, CMake 4.3.4 and Ninja
1.13.2. Set PICO_SDK_PATH, PICO_TOOLCHAIN_PATH, Python3_EXECUTABLE, picotool_DIR and
the Ninja path explicitly for your installation. Reconfigure moved caches with
CMake --fresh before building.

## Passive observer

`mrv308_observer_v2.elf` is the final working observer. Commands end in LF:
`?` identification, `s` state, `c RATE WORDS` capture GP0-9/GP28 in 32-bit words,
`b RATE WORDS` packed GP0-7 eight-bit capture, `u RATE WORDS` packed capture triggered
by UART on GP4, `a` GP28 ADC probe with explicit ERR checking. Maximum 32768 DMA
words; packed mode gives 131072 samples.

Load with picotool reboot -u -f, wait about 2 s for USB enumeration, then
`picotool load -v -x <observer ELF>`. `capture_v2.py` requires pyserial; the tested
interpreter was E:/Thonny/python.exe. Passive packed acquisition uses
`--seconds 10 --packed --capture 125000000`; UART capture uses
`--uart-trigger --capture 2000000`.

Match wiring to the recorded RP2040 pinout before comparing old decodes. The
observer neither drives board nets nor enables pulls. Slow polling counters do
not measure fast SPI frequency; use PIO data. Rediscover COM ports through USB
serial EEEEEEEEEEEEEEEE.

## External Flash reader

The separate mrv308_flash_reader.elf uses GP1=SCK, GP3=MOSI, GP5=/CS, GP7=MISO,
temporarily driving GP1/3/5. It implements only READ03, RDID9F, RDSR05.
Use **only with physical MCU NRST=0 and an already loaded blank/high-Z FPGA**,
otherwise two bus masters can contend. This reader was not active at the final
session state.

`dump_spi_flash.py --out PATH` reads JEDEC three times, checks not-BUSY, reads the
entire Flash twice and compares SHA-256. `--id-only` only identifies. Pins return
to inputs between transactions; no Flash writing or protection removal is performed.

## Analysis utilities

- analyze_flash.py / extract_packages.py: external Flash layout and package extraction.
- annotate_mcu.py: GNU Thumb disassembly annotation at application base 0x08000D00.
- decode_spi.py / decode_uart.py: saved passive captures.
- package_readback.py: raw SRAM and candidate SVF from two matching reads. Repeating it marks the new result untested; preserve the verified historical result.
- extract_sources.py: PDF extraction/connection map, requiring pypdf.
- stlink_readonly.py: standard ST-Link V2 low-level reads; use 64-bit Python and set MRV308_LIBUSB_DLL to the local 64-bit libusb library. reset-probe pulses NRST and releases it in finally. On this board, USB acknowledgement alone did not always establish physical reset.

The early analysis concerns the application extracted from external Flash. A full
direct MCU/bootloader/option-byte backup was obtained later; see
[SWD_PICO_REPORT.md](../SWD_PICO_REPORT.md).
