# FPGA loading and RX timing fixes, 2026-12-15

Current paths and commands after repository organization are in
[Programming](../../../Programming/Readme.md). This report retains the original
`0x6B21099F` run; some intermediate artifacts remain local outside Git. The final
`0x6B218499` image and its evidence are included in the repository.

Clean DONE=1 loading was achieved, and a fresh build passes setup/hold without a
waiver. The subsequent CPU/hostname failure was fixed and hardware-verified in
**0x6B218499**: [CPU/EBR fix and results](11_CPU_EBR_Diagnostics_EN_2026-12-15.md).
The original loading/RX results, including the initial CPU failure, remain below.
Full network acceptance is a separate task.

## FPGA loading

The old `xist_bit2burstsvf` path still ends at `0x068340A0`, DONE=0. Increasing both
post-0x79 delays to 250 ms did not help; explicit SRAM erase before the same burst
also failed. A historical continuous Shift-DR run checked all 2,841,864 echo bits
without errors. Changing only delays or frequency is therefore not an accepted fix.

Another converter was found in the standard `HQFPGA/build/hqdnload/cable.exe`:

```powershell
cable.exe --CovertFile image.bit --bit2BurstAndsvf --out normal --model SL12K
```

Its SVF contains 1125 configuration rows, **18 EBR blocks of 128 72-bit words**,
then full comparison of all 1125 rows. Unlike this converter, Tcl `xist_bit2svf`
omits EBR initialization. Before hardware operations, the new validator independently
matches every row, block address and EBR word against the source ASCII `.bit`.
Only the verified SRAM command sequence and erase `0E/01` are permitted.

Cable v4.2 incorrectly puts two `TDO` fields in its first IDCODE command. The loader
changes only the first to `TDI` in memory, retaining the IDCODE comparison and
leaving the original SVF unchanged.

Unmodified, this SVF sets DONE but leaves erroneous full status `0x068341A0`.
On this board, the startup `79 -> C6 -> 7A + 80 bits` sequence causes those flags.
Removing it produces **clean STATUS=0x002341A0, DONE=1**, with all 1125 rows matching
the source image on readback. The internal SL2 burst failure mechanism remains
unknown; separate configuration/EBR commands provide a verified workaround.

`host/jtag_host.py direct` now defaults to `clean`. It checks full `0x002341A0`,
not just DONE. All 1125 writes/comparisons and every EBR word are required before
PROGRAM DONE. Errors retain the original exception while independently releasing
JTAG. A 250 ms settling interval precedes SPI bring-up for PLL/reset startup.

The production **9227-command** plan matched the completed hardware trace exactly:
`verification_1215.log`, `verification_summary_1215.json` and
`hardware_vendor_direct_094302/result.json` under the local research evidence.
The final CPU image has its own complete plan and trace in the repository.

## RX hold

The former SDC misinterpreted PHY `D08:15=0x0011`: bit 3 is clear, so the internal
2 ns RX delay is disabled. The bit mask is corroborated by the
[Linux Realtek driver](https://kernel.googlesource.com/pub/scm/linux/kernel/git/torvalds/linux/+/4dce97c6c265544342e716e62fd24bbb232590c5/drivers/net/phy/realtek/realtek_main.c).
The board read back `0011` after loading. `0019` enables the delay and does not
match this timing profile.

`build/timing_release.sdc` now uses RTL8211FD Rev. 1.7 Table 60's edge-aligned window,
skew -0.5 to +0.5 ns. For HqFPGA DDR analysis, data is referenced to the preceding
opposite edge: 4 ns +/-0.5 ns. At nominal 125 MHz, 45-55% duty cycle adds +/-0.4 ns,
yielding **min 3.1 / max 4.9 ns** on both edges. These values include a half-cycle
reference shift, not an added physical PHY delay. Matched board RXC/RXD traces
remain an assumption; hardware RX acceptance is still required.

A full rebuild/route with these constraints completed as
`build/out/20261215_093423_rx_mode_fixed_1215`, BUILD_ID **0x6B21099F**,
**10577/12032 LE, 45/48 EBR, 1 PLL**, TX skew 0 ps.

| Domain | Setup WNS, ps | Hold WNS, ps |
|---|---:|---:|
| ref25 | 38991 | 514 |
| sys125 | 299 | 124 |
| sys62 | 1099 | 303 |
| rx0 | 456 | 121 |

`timing_accepted=true`, no negative paths or waiver. W-RXHOLD-1 is historical and
is no longer applied by the new packer. New build records bind PHY-mode masks to
SDC settings. The packer refuses `--phy-rx 0x0019` for this image before writing
outputs. Local evidence: `fresh_build_record_1215.json`, `fresh_build_1215.log`,
`wrong_phy_refused.log`.

## Reproduction

Use the current [Programming guide](../../../Programming/Readme.md) and final
fixture for supported paths. Historical baseline commands from `MRV308_Rebuild`:

```powershell
$python = 'C:/Users/globi/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe'
$build = 'build/out/20261215_093423_rx_mode_fixed_1215'
$out = 'evidence/direct_next_run' # new directory
powershell.exe -NoProfile -ExecutionPolicy Bypass -File host/prepare_direct_svf.ps1 -BuildDir $build -OutDir $out -Python $python
& $python -I host/jtag_host.py validate-direct --record "$build/build_record.json" --svf "$out/mrv308_rebuild_direct.svf" --plan "$out/plan.json"
```

These preparation commands require neither a serial connection nor pyserial.
The saved PowerShell bench runner handles GP14, MCU halt, factory checks and
mandatory recovery:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File evidence/fpga_research_2026-12-14/run_experiment.ps1 -Variant vendor_direct -PlanPath "$out/plan.json" -Khz 500
```

It returns nonzero if the CPU/hostname gate fails, even with DONE=1. It saves raw
JSONL replies, checks the restored factory state, releases JTAG/MCU and leaves
power on. It has no Flash-programming commands.

For a standalone load that leaves the MCU halted for subsequent measurements,
`jtag_host.py direct` is available and, like the prior Python client, needs pyserial:

```powershell
# First halt the MCU with host/rebuild_bridge.py and qualify JTAG.
& $python host/jtag_host.py direct --record "$build/build_record.json" --svf "$out/mrv308_rebuild_direct.svf" --khz 500 --result "$out/load_result.json"
```

## Checks and the original remaining failure

Loader regressions cover modified EBR words/addresses, forbidden Flash erase,
guards under Python `-O`, full readback, DONE=0, and DONE=1 with erroneous status.
Packer checks cover PHY binding and historical waiver formats. The former burst
model also passes on the new image.

| Check | Result |
|---|---|
| [Direct loader](../evidence/fpga_research_2026-12-14/test_jtag_direct.log) | 7 tests, PASS |
| [Slot packer](../evidence/fpga_research_2026-12-14/test_make_fpga_slot_1215.log) | 8 tests, PASS |
| [Former burst model](../evidence/fpga_research_2026-12-14/test_burst_1215.log) | Synthetic and fresh real image, PASS |
| Trace/source verification | Plan, readback and build provenance match |

Changed Python/PowerShell files passed syntax checks. All 78 original evidence
checksums were preserved.

After clean loading, hardware returned MAGIC=0x4D524231 and BUILD_ID **0x6B21099F**,
but `cpu_restarts` changed, hostname stayed zero and the MAC-window round trip
failed. Thus **transmitting all EBR words does not establish correct memory/CPU
initialization or operation**. An extra EBR control bit did not help and was not
added to production loading. The next diagnostic stage records trap PC/instruction
and checks actual EBR reads/writes; loader, memory synthesis and C firmware could
not yet be distinguished as causes.

New-stack DHCP/HTTP/SNTP/iperf3 and hardware RX were unaccepted; no persistent
installation was performed. Every completed attempt restored factory configuration,
released the MCU and left power on. The interrupted December 14 run is retained
without inventing a final result; recovery was completed and checked before work
resumed on December 15.
