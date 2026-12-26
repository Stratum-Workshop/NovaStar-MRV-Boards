# pico_jtag — Pico FPGA JTAG for MRV308 (bridge-6.2)

2026-12-14: GP14 supply relay added (HIGH = ON). JTAG timing and pin assignment are
unchanged. See [the stability report](../../Tests/MRV308_Rebuild/docs/09_JTAG_Stability_EN_2026-12-14.md).
Always halt the factory GD32 before qualifying or using the configuration link.

Audit 07 (2026-12-05) findings 2 and 4: the vendor row SVF does not load EBR, and the
hardware-verified Pico JTAG bridge was not part of the project.

## What is here

| File | What it is |
|---|---|
| `bridge_4_baseline.c` | Verified baseline (SWD/SPI/MDIO bridge-4.0), copied unchanged from `MRV308_Pico_JTAG_verified_20261204` (SHA-256 starts `8997bbc6`; `prepare_bridge.py` checks it). |
| `jtag_extra.inc` | FPGA JTAG over GP18 TDO, GP19 TCK, GP20 TMS, GP21 TDI. It is the verified file with one addition: an optional `P` argument on scans (see below). |
| `prepare_bridge.py` | Generates bridge-6.2 in `build_src/` and `source_manifest.json`. |
| `power_extra.inc` | GP14 relay, shared with `pico_bridge6`. `Q ?` queries, `Q 0` powers off after releasing board signals, `Q 1` powers on. Boot default: ON. |
| `artifacts/` | bridge-6.2 built 2026-12-14 with Pico SDK 2.3.0 / Arm GCC 15.2.1, RAM-only (`PICO_NO_FLASH`). |
| `test/test_jtag_extra.c` | Host test of `jtag_extra.inc` against a TAP model. |

Artifacts:

| File | Size | SHA-256 |
|---|---|---|
| `mrv308_jtag_bridge.uf2` | 218112 B | `12a0f7464d9fc700acce2a73ab767d1e608672f529dfbb838b4481e28b3aac4d` |
| `mrv308_jtag_bridge.elf` | 886720 B | `24153643c03dcf84a7d9d5b9667e6a578259b948230c0af63a7031122b5a5212` |

The same `jtag_extra.inc` is also compiled into the project's volatile-test bridge,
`../pico_bridge6/` (version `rebuild-6.2`). That bridge adds GD32 halt, PA4 SPI and MDIO
(`host/rebuild_bridge.py`), so one Pico image covers the whole volatile run:

1. halt the GD32;
2. JTAG SRAM load;
3. bring-up;
4. release.

This replaces the USB-Blaster in docs/05.

`pico_bridge6/artifacts/` remains RAM-only. `pico_bridge6/artifacts_flash/` is the
explicit Pico Flash build (`-DMRV_BRIDGE_FLASH=ON`), installed on 2026-12-14 with
the user's authorization to replace SpectraPico. Both use the same service code.
Only the Pico Flash build survives loss of USB power. This says nothing about
installing the MRV308 firmware or the FPGA burst image.

After every relay cycle, wait at least 3 seconds and halt the MCU again. `Q 0`
invalidates the previous halt/session. `J X`, `x` and `z` do not turn off GP14.

From the project directory (use a Python installation with pyserial):

```powershell
& E:\Thonny\python.exe host\rebuild_bridge.py power              # query
& E:\Thonny\python.exe host\rebuild_bridge.py power --state cycle
& E:\Thonny\python.exe host\jtag_stability.py --output evidence\new_check.json --halt --pause --power-cycle
```

## Protocol change in bridge-6.1

`J I|D <bits> <hex> [P]`:

* Without `P`, a scan behaves exactly as in the verified bridge-6.0 and ends in Run-Test/Idle.
* With `P`, the scan ends in IRPAUSE or DRPAUSE. The next DR scan from DRPAUSE then goes DREXIT2 → DRSHIFT, with no Capture-DR and no Update-DR.

That is the `ENDDR DRPAUSE` semantics the HqFPGA burst SVF needs. `xist_bit2burstsvf` (HqFPGA
3.0.5) shifts every ASCII `.bit` line, from line 16 on, under LSC_BITSTREAM_BURST (0x7A) as
one continuous DR shift: configuration rows and EBR initialisation alike.

`xist_bit2svf`, the row SVF that was verified on the board, works differently:

* It keeps only the lines of the first row width.
* So the 324 × 512-bit EBR lines of the soft-CPU image are not in it.
* That matches the audit's symptoms: RAM-backed registers read zero, and the CPU restart count reached 20178.

`build/run_build.ps1` now writes both SVFs and records:

* `bit_ebr_init_lines`;
* the SVF hashes;
* `svf_rows_digest`.

## Host side

`host/jtag_host.py`:

* `validate-burst` / `burst --svf <burst.svf> --record <build_record.json>` (or `--bit <ascii.bit>`):
  * It accepts only the vendor instruction sequence: E0, C6, 26, 79, 79, C6, 7A, 26, FF.
  * It checks every burst line against the ASCII `.bit`: 16 ones are shifted first, then each line from its first character, which is the LSB of the SVF value.
  * It plays the SVF with Pause end states.
  * It requires DONE (STATUS 0x3C bit 8) at the end.
* `svf` (the verified row path) now refuses an image whose build record shows EBR lines, unless `--configuration-only` is given. It links the played file, i.e. `prepare_svf.py`'s re-templated copy, to the record through the row digest.

`host/test_jtag_burst.py`: a fake bridge speaks the real `J` command strings over a TAP and device model. It covers:

* the real DHCP burst SVF: 1135 lines, 2 673 608 bits in one continuous shift equal to the `.bit` text;
* a synthetic image with EBR lines;
* refusal of an IDLE-ending bridge;
* refusal of a flipped bit and of an extra instruction;
* the row-SVF guard.

## Status — read before using it on the board

* **Hardware-verified:** bridge-6.0 only (2026-12-04: probe, readback, row SVF with full row verify and DONE).
* **Updated 2026-12-14:** Pause-DR BYPASS, relay cycles, MCU halt/release and full factory readback are hardware-tested in `evidence/jtag_stability_2026-12-14/` with `rebuild-6.2`.
* **Still not accepted:** complete vendor burst/EBR loading and the new network stack. Link qualification is not acceptance of these functions.
* The auditor's own experimental continuous-JTAG burst failed: status 0x06834E90, row 1 mismatch. This implementation differs from it:
  * it replays the vendor's own burst SVF exactly (the ISC/0x79 preamble, the 16-bit ones prefix, Pause-DR between lines);
  * it checks every line against the `.bit` first.

  Whether the device accepts it is still open.
* DONE proves configuration, not EBR content. The functional EBR gate is in docs/05 (G-EBR):
  * nonzero RAM-backed register defaults;
  * a stable CPU restart counter;
  * the MAC window round trip;
  * only then DHCP.
* If the burst load fails on the board, the other complete path is the GD32 passive-serial load of the binary `.bit` from a Flash slot (`host/make_fpga_slot.py`). That writes external Flash, so it needs the tested Pico SWD writer (R0) and an explicit approval for each write.

Rebuild the sources:

```powershell
& E:\Thonny\python.exe -I pico_jtag\prepare_bridge.py
```
