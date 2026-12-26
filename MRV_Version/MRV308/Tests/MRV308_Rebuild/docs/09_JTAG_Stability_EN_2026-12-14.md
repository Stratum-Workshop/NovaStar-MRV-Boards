# MRV308: JTAG stability and power relay, 2026-12-14

Historical report. Current layout and instructions:
[Programming](../../../Programming/Readme.md),
[Pico_Programmer](../../../Pico_Programmer/Readme.md).
Some intermediate traces remain local outside Git. This stage's README/summary
and the final CPU/EBR traces are included in the repository.

## Result

**After removing wiring adapters and halting the GD32, repeat JTAG tests passed
without errors.** Four full FPGA configuration reads matched the verified factory
image byte for byte. With user authorization, **rebuild-6.2 was installed in Pico
Flash**, replacing SpectraPico 1.3.0. Board power relay: **Pico GP14, 1=on, 0=off**.

Residual errors remain while the factory GD32 firmware is running. Qualified JTAG
operation requires direct wiring and an MCU halt before the operation. Concurrent
JTAG operation with running factory firmware has not been accepted.

## Milestone context

In the earlier [audit 08](08_Audit_EN_2026-12-14.md), the full design routed and
20 test/model suites passed, but hardware acceptance of the new stack remained
open. Full vendor burst loading with EBR had ended at DONE=0. Timing questions and
the mandatory B-RXH check also remained. This stage qualifies JTAG; it does not
claim successful new FPGA/EBR loading, DHCP, HTTP, SNTP or iperf.

## Wiring comparison

Tested 10, 100, 500 and 1000 kHz, with 128 IDCODE/STATUS pairs per frequency.
An error means a wrong IDCODE, wrong low IR-capture bits or any full-STATUS
difference from factory `0x00234180`, including errors that leave DONE set.

| Conditions | Failed pairs / 512 |
|---|---:|
| Original wiring with adapters, MCU running | 285 / 512 |
| Original wiring, MCU halted | 0 / 512 |
| Direct wiring, MCU running | 10 / 512 |
| Direct wiring, MCU halted | 0 / 512 |

Removing adapters substantially improved the result; MCU halt eliminated observed
errors in repeated tests. The electrical cause of the residual running-MCU errors
was not localized with an oscilloscope. Frequency changes alone did not fix the
original problem.

Early JSON `register_failures` fields checked STATUS only through DONE. The table
above was recomputed from full saved replies. Final installed-bridge tests check
all STATUS bits; `summarize.py` recomputes these strict results from raw data.

## Direct-wiring verification

| Completed run | ID/STATUS pairs | BYPASS bits | Full readback |
|---|---:|---:|---|
| bridge-6.2 RAM, original JTAG timing | 512 | 1,048,576 | 1125/1125 rows matched |
| rebuild-6.2 Flash, relay cycle 1, Pause-DR | 1024 | 1,048,576 | 1125/1125 rows matched |
| rebuild-6.2 Flash, relay cycle 2, normal BYPASS | 1536 | 1,572,864 | 1125/1125 rows matched |
| rebuild-6.2 Flash, relay cycle 3, Pause-DR | 2048 | 2,097,152 | 1125/1125 rows matched |
| **Total, zero errors** | **5120** | **5,767,168** | **4 complete reads** |

BYPASS uses reproducible random 4095-bit patterns and checks the one-bit delay,
including two scans through Pause-DR. The relay turns power off for 1 s, then on;
after 3 s the MCU is halted again.

Each dump is 334125 bytes: 1125 rows of 2376 bits. All four SHA-256 values:

`d3bff90603ac7bc36e7a27c1e99576ec9f2110b0a5883293664c1f73e9eadf12`

Historical reference: `Investigation_2026-12-02/dumps/fpga_original_sram_1125x2376_lsbfirst.bin`.
A total of 10,692,000 configuration bits were checked. The incomplete read stopped
for rewiring is excluded from these results.

## Project changes

- `pico_jtag/power_extra.inc`: shared GP14 handling for both bridges. Startup power is on. `Q ?` queries state, `Q 0` releases signals then turns power off, `Q 1` turns it on. Power-off resets MCU session state.
- `pico_bridge6`: rebuild-6.2; RAM by default, with separate `-DMRV_BRIDGE_FLASH=ON` installation build. Verified local artifacts are in `pico_bridge6/artifacts_flash/` and `pico_bridge6/artifacts/`.
- `host/rebuild_bridge.py`: both USB serial identity types and `power --state on|off|cycle`; omitting `--state` queries power.
- `host/jtag_host.py`: new bridge versions; readback, svf and burst are refused when the integrated bridge reports a running MCU.
- `host/jtag_stability.py`: reproducible checks without retry-until-success, a log of every exchange, complete reference-compared reads, Pause-DR and power cycling.

**The `jtag_extra.inc` algorithm and timing were unchanged.** Its SHA-256 remains
`6a82e2c56fcc5c103da0326fabf8e653dec2dcc6dd4a4bb9f01d48621b057b46`.
A TDO-sampling phase change was considered but reverted before hardware testing;
results use the original clocking.

The C TAP/Pause-DR model, synthetic host burst model and invalid-image/instruction
guards passed, as did Python syntax checks. The new CLI guard was tested on the
installed Pico: with a running MCU, readback refused before the first JTAG exchange
and created no dump. Model results do not prove hardware burst loading.

## Repetition and next stage

Historical commands from `MRV308_Rebuild`:

```powershell
& E:/Thonny/python.exe host/rebuild_bridge.py info
& E:/Thonny/python.exe host/rebuild_bridge.py power --state cycle
& E:/Thonny/python.exe host/jtag_stability.py --output evidence/repeat_jtag.json --halt --pause --power-cycle --readback --reference ../../Programming/Backups/original/fpga_original_sram_1125x2376_lsbfirst.bin
```

Use a new output path: the script refuses overwrite. Before loading a new image,
run `rebuild_bridge.py halt`, then JTAG commands; do not use MDIO until loading
finishes. Full reads use 500 kHz. Loading still requires DONE and functional
EBR/CPU acceptance checks.

## Final state and material

MRV308 on, GP14=1; MCU released, debug catch cleared, NRST high, Pico JTAG outputs
released. Pico runs rebuild-6.2 from Flash. GD32 and external board Flash were not
written.

The complete original 2 MiB Pico Flash was saved as `pico_flash_before.bin`, SHA-256:
`a2be386ddc872f4a349e1c3105cf6a646ea85a49ea093ef7863a6ad8cc3ffc6a`.
Installed UF2 SHA-256:
`1e1981285b228dddd95cc8231826e9c1b7e04bbb586df7bc47cef6c07d5c712c`.
Rebuilding the final source produced an identical UF2.

Materials: [evidence/jtag_stability_2026-12-14](../evidence/jtag_stability_2026-12-14/README.md).
Summary/final state: `summary.json`, `final_state.json`. Commands, replies, dumps,
build/install logs and earlier artifacts remain alongside them locally.
