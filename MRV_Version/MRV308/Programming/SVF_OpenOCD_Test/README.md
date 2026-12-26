# MRV308 / SL2-12E: verified SVF programming through USB-Blaster

Hardware test completed on 2026-11-28 (Moscow time).

## Result

Successful volatile SRAM programming and full configuration readback through OpenOCD and the connected USB-Blaster:

```text
svf file programmed successfully for 4553 commands with 0 errors
STATUS_BEFORE_COLDSTART=00234180
STATUS_AFTER_COLDSTART=002341a0
IDCODE_AFTER_COLDSTART=0c1307fd
SRAM_FULL_READBACK_AND_DONE_PASSED
OPENOCD_EXIT=0
```

The test checked 1125 configuration rows, 2376 bits per row (2,673,000 bits total), and checked DONE using status instruction 0x3C, mask 0x00000100. Runtime was approximately 11 seconds. The exact successful run is saved as `source/program_coldstart.log`.

**Conclusion concerning protection:** this particular FPGA permits loading a replacement SRAM configuration. No password or protection-removal procedure was needed. This does not establish the original image's readback policy or the external Flash's write-protection state. No Flash programming, password changes, eFuse programming or protection-unlock operation was performed.

The loaded image is a minimal blank project without actively driven user I/O. It is not the NovaStar operating firmware. The original nonvolatile image was not replaced; board power cycling had restored its original initial status during the experiment.

## Repeat the successful test

1. Keep the USB-Blaster attached to the MRV308 JTAG header and PC.
2. Power-cycle the MRV308 board supply. Reconnecting only the USB-Blaster does not reset the FPGA configuration state.
3. Run in PowerShell:

```powershell
& 'E:\Projects\ControlBoardRemake\MRV308\SVF_OpenOCD_Test\run.ps1'
```

The successful test was the first complete programming sequence after a board power cycle. Avoid running a separate ISC-enable/disable test before it. In this session, a first ISC entry after power-on permitted reading CONTROL=0x40000000; later entries after ISC_DISABLE did not. This is an observed sequencing constraint, not a complete decoding of the security registers.

The included loader can accept another already-reviewed, compatible SRAM SVF via `-SvfPath`. That option was not separately exercised with a functional user design. The supplied test SVF is the one verified on hardware.

## Software and driver arrangement

- OpenOCD: installed xPack 0.12.0+dev-01850-geb6f2745b-dirty, 2025-02-07 build.
- Cable: USB-Blaster, USB VID:PID 09fb:6001, first matching device.
- FPGA: IDCODE 0x0C1307FD, instruction register length 8.
- The system Altera USB-Blaster driver was kept in place.
- `bin/libftdi1.dll` is an isolated, minimal ABI bridge to Altera's existing D2XX API. Its source and export definition are included in `source/`. It is not a general-purpose libftdi replacement.
- The bridge loads `E:\Quartus_Prime_Lite_25.1\quartus\drivers\usb-blaster\x64\usbblstr64.dll`. This package is configured for the tested PC. A different installation path requires rebuilding the bridge.
- `bin/libusbhost.dll` is an unchanged duplicate of xPack's `libusb-1.0.dll`, used for forwarded USB API exports.
- No installed OpenOCD, driver DLL or HqFPGA executable was modified.

The Altera driver returned FT_STATUS=4 for FT_GetLatencyTimer on this cable, causing the startup line `Error: unable to get latency timer`. FT_SetLatencyTimer and actual USB writes/reads worked, and the full readback comparison passed. Judge programming by the final comparison result and process exit code; do not ignore any TDO mismatch.

## Changes required to the exported SVF

The HqFPGA downloader 4.2 converted the generated `probe.bit` with:

```text
cable.exe --CovertFile probe.bit --bit2BurstAndsvf --out normal
```

The tested SRAM SVF was adapted as follows:

- Fixed the initial duplicated `TDO` keyword to `TDI` for the IDCODE scan.
- Set ENDIR and ENDDR explicitly to IDLE.
- Removed the initial REFRESH (0x79) and burst-preamble sequence. The working run entered ISC once, directly after power-on, without this preamble.
- Inserted a settling/flush delay before SRAM erase.
- Added an explicit DONE comparison at the end.
- Preserved every configuration row's programming data and full readback comparison.

Other attempted paths were unsuccessful: Quartus's AJI-only OpenOCD rejected this non-Altera TAP and asserted; stock xPack OpenOCD could not open the cable with the installed Altera driver; unmodified initialization and Burst attempts did not complete configuration. Those failures are not evidence that this FPGA has an upload lock.

## Contents

- `mrv308_sram_test.svf`: exact successful test image; SHA-256 AE4E77DFA96FD8CB8A609C44464AE8618E569786BD2A42513E4816D0AD092CAA.
- `run.cfg`, `run.ps1`: repeatable loader using relative package paths.
- `bin/`: isolated OpenOCD and driver bridge binaries.
- `source/probe.bit`, `source/probe.v`: generated image and minimal RTL.
- `source/build_probe.tcl`: original build script, with the experiment's absolute scratch path retained for provenance.
- `source/program_coldstart.log`, `source/fresh_power.log`, `source/protection_probe.log`: hardware evidence.
- `source/ftdi_d2xx_bridge.c`, `source/bridge.def`: bridge source.

Bridge build used MSYS2 MinGW64 GCC 15.2 with its own bin directory first in PATH:

```text
gcc -shared -O2 -static-libgcc -o libftdi1.dll ftdi_d2xx_bridge.c bridge.def
```

The bridge binaries and test SVF above are the exact versions used in the successful hardware run. The path-independent wrapper was checked for PowerShell syntax, without repeating programming afterward.
