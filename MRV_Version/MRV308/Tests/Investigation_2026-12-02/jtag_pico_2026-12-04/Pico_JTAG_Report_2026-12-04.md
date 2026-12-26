# MRV308: replacing USB-Blaster with Raspberry Pi Pico

2026-12-04. Actual hardware verification of the bridge-6.0 milestone.

## Result

**Pico replaces USB-Blaster for the tested MRV308 JTAG operations:** ID/status,
configuration SRAM readout, SRAM loading and complete row comparison. USB-Blaster
was disconnected throughout.

**bridge-6.0 was built and loaded into Pico RAM**, adding JTAG to the previous
SWD/SPI/MDIO bridge. GD32 SWD was also confirmed after JTAG testing. SPI/MDIO code
was retained from the verified bridge; Ethernet and additional SPI traffic were
not newly tested in this session.

The PC uses jtag_host.py over Pico USB CDC, implementing the SVF subset used by
the verified MRV308 files. It does not claim compatibility with the native
USB-Blaster driver or arbitrary hardware. No new networking was added here.

## Confirmed wiring

| FPGA signal | Pico GPIO | Direction at Pico | FPGA ball |
|---|---|---|---|
| TMS | GP20 | Output | J5 |
| TDO | GP18 | Input | J4 |
| TCK | GP19 | Output | H3 |
| TDI | GP21 | Output | H4 |
| GND | Common Pico/MRV308 ground | Reference | Board GND |

These are GPIO numbers, not header-position numbers. Balls match the confirmed
SL2-12E-8F256C package map; board JTAG-pad numbers were not assigned by this test.
No signal swaps were required. Existing GP10 SWDIO, GP11 SWCLK, GP6 NRST and SPI
wires stayed connected. Full historical list: RP2040_PINOUT_actual_2026-12-04.txt.

## Completed checks

1. Pico initially reported **SpectraPico 1.3.0**, USB serial 5003151980927F1C. `picotool save -a -v` and read verification passed. Saved address window: 16,777,216 bytes, not independent proof of physical capacity. SHA-256: `a2be386ddc872f4a349e1c3105cf6a646ea85a49ea093ef7863a6ad8cc3ffc6a`.
2. bridge-6.0 loaded/verified in RAM; all 422 UF2 blocks lie in RP2040 RAM, starting 0x20000000 through final block 0x2001a500. Pico Flash was unchanged.
3. At nominal 10/100/500/1000 kHz, eight IDCODE reads, IR-capture low-bit checks and four 33-bit BYPASS patterns per rate: **32/32 IDCODE=0x0C1307FD, 16/16 BYPASS PASS**. This checks TDI/TDO/TAP transport, beyond merely getting TDO activity.
4. GD32 halted at reset through SWD to avoid MCU interference; NRST then high. Before erase, the same ISC session read **1125 x 2376 bits = 334125 bytes**, matching the original backup.
5. Pico replayed verified fpga_original_sram_restore_VERIFIED.svf: **4553/4553 commands, 1125 rows written, 1125 full comparisons, 1133 total TDO comparisons, zero mismatches**. DONE set, STATUS=0x002341A0. Complete cycle including pre-erase read: **66.625 s** at nominal 500 kHz.
6. Actual TDO replies independently reconstructed post-write readback. Before/after/factory data matched, SHA-256 `d3bff90603ac7bc36e7a27c1e99576ec9f2110b0a5883293664c1f73e9eadf12`.
7. SPI/reset/debug were released. Without power loss, STATUS=0x002352A0, DONE=0. The user fully power-cycled **MRV308 only**; factory STATUS then **0x00234180, DONE=1**. GD32 SWD returned DPIDR=0x2BA01477, DHCSR=0x03010000, DEMCR=0, VTOR=0x08000D00; factory code running, no debug halt, NRST high.

Rates are nominal; GPIO bit-banging and USB add overhead. Maximum physical JTAG
frequency was not measured, and 1 MHz is not a guaranteed rate or RP2040 limit.

## End state

Factory FPGA boot/DONE=1; GD32 running, NRST high, debug halt cleared. Pico ran
bridge-6.0 **in RAM only**, with JTAG/SWD released as inputs. MCU, external MRV308
and Pico Flash were not written. Pico USB power loss restores SpectraPico from
Flash; reload the RAM bridge for later JTAG work. The previous diagnostic DHCP/UDP
FPGA image was not loaded, so 192.168.1.60 is not a result of this session.

## Files and use

| File | Purpose |
|---|---|
| pico_bridge/bridge.c, jtag_extra.inc, prepare_bridge.py | Reproducible bridge sources |
| Local pico_bridge/artifacts/mrv308_jtag_bridge.elf / .uf2 | RAM-only images |
| jtag_host.py | JTAG/SRAM reads and SVF replay with mandatory TDO comparisons |
| bridge_host.py | Prior SWD/MDIO/SPI service, supporting bridge 6.0 |
| fpga_before_rewrite.bin / fpga_after_rewrite.bin | Actual matching SRAM reads |
| pico_flash_before_jtag_1.bin | Saved original Pico Flash, kept local |
| jtag_probe.json, svf_result.json, verification.json, hardware_state.json | Results |
| jtag_*_transport.jsonl, final_state_transport.jsonl | Raw commands/replies |
| fpga_original_sram_restore_VERIFIED.svf | Factory SRAM image verified here |
| SHA256SUMS.txt | Original package checksums |

Historical PowerShell workflow, with current repository-relative tool location:

```powershell
$tools = Resolve-Path MRV_Version/MRV308/Tests/Investigation_2026-12-02/jtag_pico_2026-12-04
$python = 'E:/Thonny/python.exe'
$picotool = 'C:/Users/globi/.pico-sdk/picotool/2.3.0/picotool/picotool.exe'
& $picotool load -f -v -x (Join-Path $tools 'pico_bridge/artifacts/mrv308_jtag_bridge.elf')
& $python (Join-Path $tools 'jtag_host.py') probe
```

In the original session, the bridge was already active and only probe was needed.
If automatic BOOTSEL is unavailable, connect Pico USB while holding BOOTSEL and
repeat loading. MRV308 power is controlled separately.

To repeat the same-image test, start from a fresh factory board power-on:

```powershell
$backup = Join-Path $tools ('fpga_before_' + (Get-Date -Format 'yyyyMMdd_HHmmss') + '.bin')
& $python (Join-Path $tools 'bridge_host.py') halt
& $python (Join-Path $tools 'jtag_host.py') svf --svf (Join-Path $tools 'fpga_original_sram_restore_VERIFIED.svf') --backup-before-erase $backup
& $python (Join-Path $tools 'bridge_host.py') release
```

Then fully power-cycle MRV308. `--backup-before-erase` saves current rows and
**refuses erase if they differ from the selected SVF**: this tests rewriting the
same image. To intentionally load another image, first readback/save the current
one, end the session/power-cycle, then load the reviewed SVF without that flag.
Do not repeat ISC entry without fresh power if CONTROL differs from 0x40000000.
TDO mismatch stops playback; DONE never substitutes for comparing all rows.

Supported subset: SIR/SDR up to 4096 bits, ENDIR/ENDDR IDLE, STATE RESET/IDLE,
RUNTEST IDLE with TCK count/minimum time. Unsupported commands are rejected before
hardware access. Only SRAM erase parameter 01 is allowed; full masks are required,
and PROGRAM DONE follows 1125 comparisons. Historical Program FUSE MAP comments
refer to the SRAM configuration map; this sequence does not program eFuse.

The DHCP/UDP SVF also parsed all 4553 commands but was not reloaded in this session.
Other JTAG/NVM operations, arbitrary SVF compatibility and USB-Blaster USB-device
emulation were not tested. USB-Blaster itself is unnecessary for these verified
MRV308 operations.

## Build tools

Pico SDK 2.3.0, ARM GCC 15.2.Rel1, CMake 4.3.4, Ninja 1.13.2, picotool 2.3.0.
Hardware scripts used E:/Thonny/python.exe 3.8.10 with pyserial; file preparation/
verification also used Python 3.12. PICO_BOARD=pico, PICO_PLATFORM=rp2040,
**PICO_NO_FLASH=1**. SDK/compiler/USB drivers are external. Configure explicitly
with PICO_SDK_PATH, PICO_TOOLCHAIN_PATH, Python3_EXECUTABLE, picotool_DIR and Ninja;
original settings are recorded in configure.log.
