# CPU and EBR fix, 2026-12-15

## Result

**Ordinary CPU autoboot was verified on hardware for image 0x6B218499.**
[Build/timing](../fixtures/20261215_181905_cpu_hostname_final_1215/build_record.json),
[hardware result](../evidence/fpga_research_2026-12-14/hardware_vendor_direct_182536/result.json),
[verified machine summary](../evidence/fpga_research_2026-12-14/cpu_fix_verified_1215.json).

- Clean direct JTAG SRAM load: STATUS=002341A0, DONE=1, all 1125 rows matched.
- CPU_RESTARTS=0 -> 0; hostname `MRV308_Rebuild`; default MAC 024D52560308.
- Test MAC 02AA12345678 read back, original MAC restored.
- All 24 KiB of the **current firmware** were separately written/read through a diagnostic port: 6144/6144 words, [run 105537](../evidence/fpga_research_2026-12-14/hardware_vendor_direct_105537/result.json). The verifier matched every transmitted/read byte to the final build's lane files. Earlier run 104211 checked the complete original EBR initialization.
- PHY TX=0109/RX=0011 matched the SDC profile.
- 10490/12032 LE, 47/48 EBR, 1 PLL; all timing passes without a waiver:

| Domain | Setup, ps | Hold, ps |
|---|---:|---:|
| ref25 | +38991 | +514 |
| sys125 | +492 | +90 |
| sys62 | +525 | +264 |
| rx0 | +479 | +76 |

The workaround uses explicit 9-bit EBRs for code and the CPU/SPI window, cancels
memory requests during reset and publishes hostname readiness after filling the
string. The precise primitive/bitgen cause of the original inferred design's
model/hardware discrepancy remains unknown; the workaround itself passed on hardware.

Checks: core 24306 PASS, separate reset regression PASS, canonical SoC 39 PASS,
generated EBR RTL with vendor models 39 PASS, EBR generator 4 PASS, direct loader
7 PASS, slot packer 8 PASS. All 78 original evidence checksums were preserved.
Full network acceptance, hardware qualification of all network EBR buffers and
sustained load remain open. The old burst path is separately documented in report
10; these results use validated clean direct loading. Tests used SRAM, not Flash.

## Established observations

The first diagnostic image, `20261215_095823_cpu_diag_1215`, adds only trap PC/IR
and the word accepted at instruction-fetch address 0. Deliberately corrupting an
instruction in simulation produced PC=4, IR=FFFFFFFF, first word=00005197. The SoC
model with real firmware passed 39 checks.

After a full clean hardware load and comparison of all 1125 configuration rows,
STATUS=002341A0, but **trap PC=0, IR=0, first word=0**, instead of AUIPC 00005197
from `fpga_fw/build/fw.lst`. This explains restarting: the core correctly treats
zero as an illegal instruction. The cause of the incorrect memory read still
required investigation.

Moving all 2304 EBR words after configuration readback did not help.
Runs: `hardware_vendor_direct_100439`, `hardware_vendor_direct_100613`.

## Direct memory access with CPU held in reset

`20261215_101008_cpu_probe_1215` holds the CPU in reset and adds diagnostic code access:

| SPI | Purpose |
|---|---|
| 003C / byte write 003F | bit 0: hold CPU, initially 1 |
| 0040 / write 0042-0043 | Word address 0-6143 |
| 0044 | Read code word, big-endian SPI |
| 0048-004B | Write four word bytes; increment address after 004B |

These ports exist only in separate diagnostic RTL variants, not canonical `rtl/`.
Code probes are unused after releasing the CPU. The model checks both banks,
byte writes, neighboring-byte preservation and real firmware startup after release:
PASS. The canonical SoC check also passed 39 checks.

On hardware, the SPI address register returned written 00001234 and auto-increment
returned address 1 after a word write. EBR reads did not correspond to the selected
address: word 0 returned **50E6A623**, a real instruction from address 00D0. Other
addresses returned wrong or zero data. After writing A5C39E71, the read returned
**00005197**, the original firmware word, instead of the pattern. Memory was neither
entirely empty nor correctly accessible. This test does not distinguish a failed
write from stale read data.

TAP reset, BYPASS and JTAG release did not change the result.
Runs: `hardware_vendor_direct_101623`, `hardware_vendor_direct_102008`.

The exported post-route netlist with vendor EBR models correctly reads the first
instructions and returns A5C39E71 after writing. This checks a particular memory
port with forced core clock/reset, without SDF. Missing DPR16X4C was replaced by a
simple distributed-memory model unused by this test. **It is not a full hardware
simulation.**

## Small hardware EBR control design

A separate CPU-free image contains inferred 8-bit RAM and explicit 18-bit EBR.
Its first version showed HqFPGA ignores the initial `for` loop; that faulty image
and FAIL result were retained. Initialization was changed to `$readmemh`, which
production firmware had already used.

The corrected hardware control passed:

- Nine addresses in each block with known initialization values.
- 18-bit EBR reads with byte-enable 00 and 11.
- C7 write/read in the 8-bit block and 003C3C in the 18-bit block.
- Ordinary SPI register write/read.

Run `hardware_vendor_direct_103220`: `ebr_smoke.passed=true`.
Explicit PCLK6 also passed (`hardware_vendor_direct_103513`), but its SVF was
bit-identical to the previous image, not a separate configuration variant. Working
EBR in a small image does not qualify the full SoC memory interface.

## Verified workaround

`make_cpu_ebr9.py` generates a separate design with explicit 9-bit EBRs for code
byte lanes and the CPU/SPI window, replacing byte enables with separate WEs.
Initialization uses the same eight lane files; RAM_B_AW=11. Vendor-EBR simulation
checked both banks, byte writes and actual firmware startup: PASS.
Build `20261215_102734_cpu_ebr9_1215`: 10753 LE, 47/48 EBR; timing accepted without
waiver: sys125 +423/+89 ps, sys62 +2081/+166 ps, rx0 +617/+78 ps (setup/hold).

**On hardware, the workaround restored access to all 24 KiB of code and CPU operation.**

| Run | Result |
|---|---|
| `hardware_vendor_direct_103856` | All 6144 words written/read; correct hostname and MAC window. One trap at diagnostic-reset release; strict CPU gate correctly stayed FAIL |
| `hardware_vendor_direct_104211` | No SPI firmware upload; all 6144 original EBR-initialized words matched. After preparing word 0 and releasing reset, CPU_RESTARTS=0 -> 0, correct hostname/default MAC, test MAC read and original restored; CPU gate PASS |

Before PROGRAM DONE, the second run also checked all 1125 configuration rows and
transmitted all 2560 EBR words. SPI code readback separately confirms user-memory
contents, beyond simply transmitting initialization words.

## Reset release and canonical build path

A separate reset-handshake defect was found: `rv32_core` kept `mem_valid=1` while
held in reset. After the last probe read, the slave could acknowledge stale data
on the first CPU-start cycle. A control test ending with a zero word reproduces
one trap on the old core (FAIL), while canceling the request during reset passes
without a trap. This explains the single startup trap in the first successful
memory run, not the original continuous full-image failure.

Canonical `rtl/rv32_core.v` now cancels requests during reset. Core simulation
(24306 checks) and canonical SoC simulation (39 checks) passed again.

`build/run_build.ps1` now defaults to `-EbrBackend byte9`. `build/emit_ebr9.py`
generates synthesizable SoC RTL from the behavioral source and copied lane files.
The original is retained as `mrv_soc_inferred.v` in the output directory.
`ebr_backend.json` binds hashes of input, output, generator and every lane file;
its hash is included in the build record. Existing outputs are not overwritten.
Four generator tests pass, including independent reconstruction of all 24576
firmware bytes from INITVAL parameters.

The first ordinary image, `20261215_104328_cpu_ebr9_release_1215`, passed hardware
autoboot (`hardware_vendor_direct_104928`). An additional model then exposed a
hostname initialization race: length became visible before string bytes.
`fpga_fw/main.c` now writes HOSTNAME_LEN after all 32 bytes. Old firmware scored
38/39 with vendor EBR; fixed firmware 39/39, without weakening test expectations.

Build `20261215_105350_cpu_hostname_fixed_1215` and its simulation were interrupted
before completion. The build remains marked incomplete. Simulation was later
completed to PASS and its RTL hashes matched to the final build.

Final ordinary image without diagnostic ports:
**`20261215_181905_cpu_hostname_final_1215`, BUILD_ID=0x6B218499**.
Run `hardware_vendor_direct_182536` passed without SPI code upload or manual CPU
reset release. `verify_cpu_fix.py` checked the entire JTAG plan/trace, source and
firmware hashes, model, CPU/hostname/MAC, PHY mode and factory recovery.

Factory PHY reset leaves TX=0009. The native runner's `-PreparePhy` applies only
the required bits, like `host/rebuild_bridge.py bringup`, and reads back
TX=0109/RX=0011. These volatile MDIO settings disappear after a power cycle.

Normal build: `build/run_build.ps1`, optionally `-Python <python.exe>`.
Old diagnostic RtlDir variants require `-EbrBackend inferred` to avoid applying
the backend twice to already prepared RTL.

All hardware runs use `run_experiment.ps1` and save raw JSONL. Every completed run
restored factory STATUS=00234180, released MCU/JTAG and left power on. Flash,
option bytes and Pico persistent memory were not written.
