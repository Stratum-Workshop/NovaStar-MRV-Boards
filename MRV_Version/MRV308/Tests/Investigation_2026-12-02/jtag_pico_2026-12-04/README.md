# MRV308 Pico JTAG replacement, hardware verified 2026-12-04

Pico bridge 6.0 replaces the disconnected USB-Blaster for the tested MRV308 FPGA
ID/status, configuration SRAM read, SRAM programming and full row verification.
It uses its own USB CDC command transport with `jtag_host.py`.

JTAG: GP20=TMS, GP18=TDO, GP19=TCK, GP21=TDI, common GND.
Existing SWD: GP10=SWDIO, GP11=SWCLK, GP6=NRST. No signal swaps were needed.

See `Отчёт_Pico_JTAG_2026-12-04.md` for the detailed report and PowerShell commands.
The compiled ELF/UF2 files in `pico_bridge/artifacts/` are RAM-only. Load the ELF
with picotool `load -f -v -x`; the device currently already runs this RAM bridge.
After Pico loses USB power its unchanged SpectraPico Flash firmware starts again.

Actual evidence: 32 IDCODE checks, 16 BYPASS patterns, before-erase backup matching
the original image, all 4553 SVF commands, 1125 rows programmed, 1125 rows compared,
zero mismatches, DONE=1. The 66.625-second cycle includes the additional backup read.
Final state after the user's MRV308 power cycle: factory FPGA boot, STATUS=00234180,
MCU running, NRST high, JTAG/SWD released. Permanent Flash was not written.

Offline verification: `verify_artifacts.py` reconstructs before/after SRAM from the
raw transport and checks the original SHA-256, full SVF result and RAM-only UF2
addresses. Run it with Python and pyserial available; it makes no hardware calls.
It rewrites its deterministic verification JSON and the reconstructed after image.

`prepare_bridge.py` regenerates the source from the included bridge 4 baseline and
`jtag_extra.inc`. SDK/toolchains are external; see the report for versions/variables.
`jtag_host.py validate-svf --svf <file>` validates the supported SVF subset offline.
`probe` is a non-configuration-writing ID/status/BYPASS check.
`readback --out <new.bin>` reads SRAM via ISC. For another ISC session use a fresh
MRV308 power cycle and the reset/SWD workflow in the report. Programming requires
the MCU to be stopped; `bridge_host.py halt` does this through the existing SWD.
Use the full SRAM comparison and inspect DONE; never ignore TDO mismatches.

Pico's saved Flash file contains picotool's 16 MiB address window, not a proven
physical-capacity declaration. It was saved with verify before loading the RAM tool.
The archive retains prior reports/archives unchanged; requirements at the project
root now include this verified Pico alternative in the materials list (version 1.1).
