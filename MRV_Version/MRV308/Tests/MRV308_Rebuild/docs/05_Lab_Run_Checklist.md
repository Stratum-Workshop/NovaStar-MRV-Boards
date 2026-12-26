# MRV308_Rebuild — lab-run checklist

Status: written 2026-12-04 from the offline design. No step below has been run. Use this file as the run sheet on the lab machine. Tick each box and put the evidence file next to it. Test IDs refer to [docs/04](04_Acceptance_Test_Plan.md); requirement R0–R3 to [docs/02 §5](02_Boot_Flash_Recovery_Plan.md).

## How to use it

* Phases run in order. A **gate** ends each phase: do not start the next phase until every item of the gate is ticked.
* Each step lists **Do**, **Expect**, **Evidence** (a file under `evidence/`) and, where it matters, **Stop if**. On a stop: write down what happened, do not improvise a workaround on the board, and continue only after the cause is understood.
* Paths are relative to `MRV308_Rebuild/` unless stated. `<BOARD>` is the address the board actually leased; never assume 192.168.1.60. `<PC>` is the lab PC's LAN address.
* Python commands assume `python` is Python 3 with the packages from A1.

## Rules that hold in every phase

* **No persistent write without R0–R3.**
  * R0 is the passed writer scratch test, E5.
  * R1 is the backups re-hashed, A2.
  * R2 is the volatile FPGA test passed, phase D.
  * R3 is the user's approval of that specific write.
  * Every write goes through `host/flash_writer.py`, prints a plan, and needs its own `--approve <token>`. A token is valid for one plan, on the day it was issued.
* **Areas never written:**
  * External Flash 0x000000–0x2FFFFF.
  * GD32 0x08000000–0x08000BFF (bootloader).
  * GD32 option bytes.

  The writer refuses these by construction. Do not use any other tool (ST-Link utilities, vendor programmers) on this board.
* **Never issue a software reset to the GD32** (no SYSRESETREQ / AIRCR write, no "reset" button in a debugger GUI). When SWRSTF is set, the factory bootloader copies the factory package over the internal application. Restart the board by power cycle or with the bridge or writer `release`/`Z` commands, which use NRST.
* **PB4 is both the PHY MDC and the FPGA DCLK.** Run no MDIO command while an FPGA load is in progress.
* Keep the factory restore path at hand. FPGA: `dumps/fpga_original_sram_restore_VERIFIED.svf`. MCU, from E5 on: `flash_writer.py restore-mcu`.

---

## Phase A — bench preparation (nothing touches the board)

- [ ] **A1 Tools installed and versions recorded.**
  * **Do:** install or locate the following, then record versions with the snippet below.
    * HqFPGA, e.g. `E:\Projects\Tests\ControlBoardRemake\HQFPGA\build\win_x64\bin\hqfpga.exe`.
    * The board's verified OpenOCD + USB-Blaster bundle (`SVF_OpenOCD_Test/bin/` with `run.cfg`).
    * Icarus Verilog.
    * Pico SDK + picotool.
    * `arm-none-eabi-gcc` with newlib-nano.
    * A host C compiler (gcc, clang or MSVC).
    * Python 3 with `pyserial`, `scapy`, `playwright` (then `python -m playwright install chromium firefox`).
    * Npcap.
    * A pinned iperf3 binary.
    * A 3.3 V USB-UART adapter.
    * A bench supply with a meter (M-3).
    * A relay-switched supply (L-2).
  * **Evidence:** `evidence/bench_tools.txt`.
  ```powershell
  $o = "evidence\bench_tools.txt"; New-Item -ItemType Directory -Force evidence | Out-Null
  "date: $(Get-Date -Format o)" | Set-Content $o
  foreach ($c in 'iverilog -V','arm-none-eabi-gcc --version','gcc --version','picotool version','python --version','iperf3 --version') { "== $c" | Add-Content $o; try { Invoke-Expression $c 2>&1 | Select-Object -First 2 | Add-Content $o } catch { "missing" | Add-Content $o } }
  ```
  * Also note in that file:
    * the HqFPGA build/version string;
    * the iperf3 binary SHA-256 (`Get-FileHash`);
    * the PC NIC model, driver and link speed;
    * the switch between PC and board.
- [ ] **A2 Backups re-hashed (R1).**
  * **Do:** in `Investigation_2026-12-02/`, check every line of `SHA256SUMS.txt`:
  ```powershell
  cd ..\Investigation_2026-12-02; Get-Content SHA256SUMS.txt | ForEach-Object { $h,$p = $_ -split '\s+',2; $a=(Get-FileHash $p -Algorithm SHA256).Hash.ToLower(); if ($a -ne $h) { "MISMATCH $p" } } | Tee-Object ..\MRV308_Rebuild\evidence\backup_verify.txt
  ```
  * **Expect:** no output (no mismatch). Also check that `dumps/mcu_pico_swd/GD32F330G8U6_internal_flash_08000000_64KiB_read1.bin` hashes to `6850a826…3c33`; `flash_writer.py` refuses any other file.
  * **Stop if:** any mismatch. The backups are the only way back.
- [ ] **A3 Reference documents at hand.** Several firmware and RTL constants are marked VERIFY and can only be checked against these:
  * the GD32F3x0 **User Manual** (FMC, RCU, GPIO, SPI, ADC, USART; the `[U]` entries in `fw/gd32f330.h`);
  * the **GD25Q32** data sheet (status register bits, tSE and tPP maxima);
  * the **RTL8211FD** data sheet (RGMII timing, already in `analysis/datasheets/`).

  The first two are not in the project folder.
- [ ] **A4 Bench record started** (docs/04 §0 table): PC OS build, MTU, VPN state, route to the board, iperf3 version, switch. `host/iperf_matrix.ps1` fills its part automatically later.

**Gate A:** A1–A4 ticked; R1 holds.

---

## Phase B — simulation and host unit tests (no board)

- [ ] **B1 Unit testbenches.**
  * **Do:** `tb\run_unit_tbs.ps1 -IcarusBin <dir>`.
  * **Expect:** `PASS` for `spi_regs_slave`, `icmp_engine` and `dhcp_client`.
  * **Evidence:** `tb/tb_*.log`.
  * A first run finds testbench bugs as well as RTL bugs. Fix them, and record each RTL fix in the README findings.
- [ ] **B2 TCP engine testbench.** `tb\run_tcp_engine.ps1` → `-> PASS`. Then add the missing cases listed in the README (LAST_ACK, simultaneous close, zero window, back-to-back segments).
- [ ] **B3 Fast-path testbench.** `tb\run_fast_path.ps1` → `-> PASS`.
- [ ] **B3a Soft-CPU testbench (docs/01 §8.5).** `tb\run_rv32_core.ps1 -IcarusBin <dir>` → `PASS`. It passed on 2026-12-04 with 24306 checks; repeat it on the lab machine. **Evidence:** `tb/tb_rv32_core.log`. B1–B2 stay as the behavioural reference the slow-path firmware must match; they are not release modules any more.
- [ ] **B3b Soft-CPU firmware host tests (docs/01 §8.7).** `fpga_fw\build.ps1`, then `fpga_fw\test\run_host_tests.ps1` → `139 checks, 0 failed -> PASS` (passed 2026-12-05). **Evidence:** `fpga_fw/test/test_fw.log`, `fpga_fw/build/size.txt`.
- [ ] **B3c Soft-CPU subsystem bench.** `tb\run_mrv_soc.ps1 -IcarusBin <dir>` → `39 checks, 0 failed -> PASS` (passed 2026-12-05). It builds the firmware and runs it on `rv32_core` inside `mrv_soc`. **Evidence:** `tb/tb_mrv_soc.log`.
- [ ] **B4 Firmware host unit tests (T-6).**
  * **Do:** `fw\test\run_tests.ps1`, or `make test` in `fw/`.
  * **Expect:** `test_sntp`, `test_journal`, `test_store`, `test_recovery`, `test_calib`, `test_http`, `test_telemetry`, `test_iperf3`, `test_jobs` and `test_main` each end in `0 failures -> PASS`. `test_http` also checks that every JSON document the firmware writes parses (H1). `test_telemetry` prints the worst-case sizes of `/api/s`, `/api/id` and `/api/ctr` as `info:` lines; record them. `test_store` also confirms that the firmware and the host tools agree on the manifest layout and on the MAC (S2, S3).
  * **Evidence:** `fw/test/test_sntp.log`, `test_journal.log`, `test_store.log`, `test_recovery.log`, `test_calib.log`, `test_http.log`, `test_telemetry.log`, `test_iperf3.log`, `test_jobs.log`, `test_main.log`.
- [ ] **B5 Firmware compiles.**
  * **Do:** `make` in `fw/`.
  * **Expect:**
    * no errors;
    * `build/app.map` shows the stack reserve of at least 1.5 KiB (the linker asserts it);
    * the image fits 0xEB00 bytes.

    Expect a few KB of soft-float library from `fw/calib.c` (double arithmetic).
  * **Evidence:** the size report in `evidence/fw_build.txt`.
- [ ] **B6 `[U]` registers checked.** Compare every `[U]` line of `fw/gd32f330.h`, and the FMC constants at the top of `pico_writer/writer.c`, with the User Manual. Mark each one `[V]` or correct it. **Evidence:** a list of the changes.

**Gate B:** B1–B6 pass. No RTL module goes onto hardware with a failing bench.

---

## Phase C — FPGA builds (no board)

- [ ] **C1 Ablation rows A0–A4 (B-1).** Build them with the same tool, SDC and seed to settle the parser choice and the real LE headroom (architecture §8). **Evidence:** `build/ablation.csv` plus the logs.
- [ ] **C2 Release build.**
  * **Do:** `build\run_build.ps1` (HqFPGA defaults to `..\HQFPGA\build\win_x64\bin\hqfpga.exe`; pass `-HqFpga` for another copy). `-RtlSet` defaults to `-infer_rom off`, because HqFPGA 3.0.5 crashed while inferring a ROM (the old busy ROM; the soft-CPU top has none). Do not add `-ram_infer_min_size`: it turns the TCP slot RAMs back into flip-flops (+2.7k LE). The script builds the soft-CPU firmware first (`fpga_fw\build.ps1`; skip it with `-NoFirmwareBuild`) and copies its eight lane images (`fw_lane0..3.hex`, `fw_lane0..3b.hex`) into the output folder. **Current blocker:** routing (docs/01 §8.7). After the 2026-12-05 cuts the release top packs at 11828/12032 LE (98.3 %) and 45/48 EBR, but only because the packer squeezes to its 98 % area limit; the natural count is about 13.1k. Placement of `lecut3` closes with WNS −6.28 ns, and its `-effort extra` route had not converged after about 13 h (unrouted sinks still rising in round 2). **Stop if** the route does not complete or timing fails: take the remaining LE candidates in docs/01 §8.7 before any SRAM load. The engine top it replaced was at 29708 LE. Audit 07 (2026-12-05) confirmed the blocker independently: placement WNS −7.877 ns, and a `-effort low` route still unconverged after 900 s. **Update 2026-12-05 (cuts #4/#5 plus pipelining, docs/01 §8.7):** the natural count is down to 10484 LE (87 %, `route_lecut10b`). A 10447-LE diagnostic routed completely. Placement of lecut10 ends at WNS −4.14 ns (router estimate −2.95 ns), so timing is not closed yet. The RGMII RX hold (rx0 about −0.6 ns) needs a decision on the PHY RX delay. **Update 2026-12-05 (timing rounds 3/4, docs/01 §8.7):** `route_tc7` (`out/20261205_202527_route_tc7`, 10582 LE) routed completely in about 4 minutes. Every internal path meets setup and hold: sys125 +207/+81 ps, sys62 +358/+115 ps, rx0 setup +755 ps. The TX pin gate passes (`tx_skew_ps` 0, `rgmii_io_constrained: true`). The only remaining failure is the RGMII RX input hold: the five `phy0_rxd`/`phy0_rx_ctl` pins at −619 ps. So `timing_accepted` is still false, pending the PHY RX delay decision (C3). **Update 2026-12-06:** the user decided to waive that hold and test it on the board (W-RXHOLD-1, `build/timing_waivers.json`, docs/01 §8.7). The board-test candidate is `release_w3` (`out/20261206_134917_release_w3`, BUILD_ID 0x6B1567DD, 10579 LE).
* **Timing:** setup/hold sys125 +359/+311 ps, sys62 +993/+110 ps, rx0 setup +776 ps; TX skew 0 ps. `timing_accepted_with_waivers: true` (`timing_accepted` stays false by design).
* **Images:** both SVFs and the binary `.bit` are present, with 324 EBR init lines. `validate-burst` passes offline.

A release slot from it needs D6b (B-RXH) passed, then `make_fpga_slot.py --waiver-checked W-RXHOLD-1` (G1).
  * **Expect:**
    * LE ≤ 12032;
    * `build_record.json` (2026-12-05 format) with:
      * `routed: true`;
      * every `timing.domains` entry with setup and hold ≥ 0;
      * `unconstrained_clock: false`;
      * `rgmii_io_constrained: true`;
      * `timing_accepted: true`.

      "completed" alone only says every tool step returned; audit 07 found it set on a SEVERELY FAILED build. `make_fpga_slot.py` refuses a record without `timing_accepted` unless `--diagnostic` is given. That marks the slot, and `/api/id` then shows `fpga.img = "diag"`.
    * BUILD_ID, `bit_ebr_init_lines` (> 0 for the soft-CPU image: its firmware lives in EBR), and both SVFs with their SHA-256: `mrv308_rebuild_vendor.svf` (rows only) and `mrv308_rebuild_burst.svf` (complete, with EBR);
    * LE/EBR/PLL in the record. `make_fpga_slot.py` copies them into the slot header, and the GD32 reports them in `/api/id`. The FPGA's own STATIC words stay 0 (B-4).

    If HqFPGA does not pick `mrv308_rebuild_top` automatically, find its top-selection command and add it to the script.
  * **Evidence:** `build/out/<UTC>/`.
- [ ] **C3 RGMII I/O constraints.** Fill in `set_input_delay`/`set_output_delay` in `build/timing_release.sdc` from the RTL8211FD data sheet, rebuild, and get them accepted by HqFPGA. RX is filled in (2026-12-04, Table 60; HqFPGA reads the file without error). TX (2026-12-05): HqFPGA does not time ports against a forwarded generated clock. So the TX pins carry report-only output delays against sys125, and `run_build.ps1` gates their skew: all six pins must arrive within ±0.5 ns of TXC (`tx_pin_arrival_ps`, `tx_skew_ps`). `route_tc7` passes that gate with skew 0. Open item: RX hold −619 ps on the input stage (docs/01 §8.7). **Expect (B-2):** setup and hold WNS ≥ 0 *with* the I/O constraints active. `run_build.ps1` sets `rgmii_io_constrained` only when an active `set_output_delay … phy0_txd` line is in the SDC. Until then no build can be `timing_accepted`.
- [ ] **C4 No test-only modules in the release netlist (B-3).**
- [ ] **C5 Volatile load prepared (audit 07 finding 2).** The row SVF (`xist_bit2svf`, and `prepare_svf.py`'s re-templated copy of it) carries **no EBR initialisation**. On the soft-CPU image that means no firmware: RAM-backed registers read zero and the CPU restarts endlessly.
  * **Do:** `python host\jtag_host.py validate-burst --svf build\out\<UTC>\mrv308_rebuild_burst.svf --record build\out\<UTC>\build_record.json`.
  * **Expect:** `VALIDATED burst SVF`, with every line matching the ASCII `.bit` and the EBR line count equal to the record's (the audit counted 324).
  * **Do not** use `jtag_host.py svf` for this image. Its guard refuses an image with EBR lines unless `--configuration-only` is given.
  * **Evidence:** the burst SVF's SHA-256 from the record.

**Gate C:** C2–C5 done and B-2 passes.

---

## Phase D — volatile hardware test (nothing persistent; satisfies R2)

Setup:

* board powered;
* Pico on GP1/3/5/6/7/10/11 as wired, **plus GP18 TDO, GP19 TCK, GP20 TMS, GP21 TDI to the FPGA JTAG**, wired as for the hardware-verified Pico JTAG of 2026-12-04 (`MRV308_Pico_JTAG_verified_20261204`, pinout file);
* no USB-Blaster (audit 07 finding 4);
* PC on the same LAN.

- [ ] **D1 Load rebuild-6.1.** This is `pico_bridge6/` with the verified JTAG of `pico_jtag/jtag_extra.inc` compiled in; it was built 2026-12-05 and not yet run on hardware.
  * **Do:** `picotool load -x pico_bridge6\artifacts\mrv308_rebuild_bridge.elf`, then `python host\rebuild_bridge.py info`.
  * **Expect:** `"version": "rebuild-6.1"` and `"jtag_pause_end": true`.
- [ ] **D2 Halt the GD32.**
  * **Do:** `python host\rebuild_bridge.py halt`.
  * **Expect:** `"success": true` and `"pa4_toggle_ok": true`.
  * **Stop if:** the PA4 read-back fails, because the FPGA chip-select path then doesn't work.
- [ ] **D2b JTAG probe through this image.**
  * **Do:** `python host\jtag_host.py probe`.
  * **Expect:** at every speed from 10 to 1000 kHz, 8 × IDCODE `0C1307FD`, IR capture `…01`, and 4 BYPASS patterns, exactly as with the verified bridge-6.0.
  * **Stop if:** anything differs. Then repeat with `pico_jtag/artifacts` (bridge-6.1, JTAG only) to separate wiring from firmware.
- [ ] **D3 SRAM load: burst, complete with EBR.**
  * **Do:** `python host\jtag_host.py burst --svf build\out\<UTC>\mrv308_rebuild_burst.svf --record build\out\<UTC>\build_record.json`. Run no other bridge command during the load.
  * **Expect:** `"success": true`, `"done": true`, and `burst_lines` = the record's `bit_rows` + `bit_ebr_init_lines` + the preamble and postamble lines.
  * **Not yet proven on hardware.** The audit's own experimental continuous burst failed (status 0x06834E90, row 1 mismatch). This one replays the vendor `xist_bit2burstsvf` sequence exactly, so record the result either way.
  * **Stop if:** DONE is clear. Restore with the verified row SVF (`dumps/fpga_original_sram_restore_VERIFIED.svf`, `jtag_host.py svf --configuration-only`) or by power cycle. The other complete path is the GD32 passive-serial load from a Flash slot (phase G), which writes Flash and needs R0 and an approval per write.
- [ ] **D3b EBR functional gate (G-EBR).** DONE proves configuration, not EBR content. `rebuild_bridge.py bringup` checks this first and stops before writing anything if:
  * the soft-CPU restart counter (0x002C, bits 31:16) changes over 2 s; or
  * the window hostname written by the firmware at start does not read `MRV308_Rebuild`.

  **Expect:** `EBR gate: soft-CPU restarts N -> N …, window hostname 'MRV308_Rebuild'`. The MAC/NET_CTRL round trip in D4 is the second half of the gate. Run DHCP only after both pass.
- [ ] **D4 Bring-up.**
  * **Do:** `python host\rebuild_bridge.py bringup --build-id <C2 BUILD_ID>`.
  * **Expect:**
    * the EBR gate passes (D3b);
    * MAGIC `MRB1` and the matching build;
    * CLKOUT 25 MHz true;
    * UID `32375B0D 01183338 36303736` (as in the SWD report) and MAC **`02:98:a6:2a:45:df`**, precomputed in `fw/test/test_store.c`. A different UID means a different GD32 is attached: stop and check;
    * NET_CTRL and MAC read back equal to what was written.
  * **Stop if:** MAGIC is wrong. The SPI link or the load is then at fault.
- [ ] **D5 DHCP and identity (N-1, volatile).**
  * **Do:**
    1. Start `python host\dhcp_sniff.py --iface <nic> --mac <board MAC> --seconds 300`.
    2. In parallel, run `python host\rebuild_bridge.py watch --until-bound`.
  * **Expect:**
    * bound;
    * every DISCOVER/REQUEST carries option 12 `MRV308_Rebuild`;
    * the router's fresh client list shows the name. Take a screenshot.
  * **Evidence:** `evidence/dhcp_<UTC>.json`/`.pcap`, `evidence/bridge6/leased_address.json`.
- [ ] **D6 Ping (P-1, P-2 register path).**
  * **Do:**
    * `ping -n 100 <BOARD>` and `ping -n 20 -l 1024 <BOARD>`;
    * `ping -n 5 -l 0 <BOARD>`: the zero-data case fixed during the testbench work;
    * `python host\rebuild_bridge.py ping --target <PC> --count 100 --interval-ms 100`.
  * **Expect:** 0 % loss on the idle LAN, and replies with the correct sequence numbers.
- [ ] **D6b B-RXH: RGMII RX hold waiver check (W-RXHOLD-1).** The C2 build is accepted only with the timing waiver in `build/timing_waivers.json`: the five RX input pins show −619 ps hold in STA (docs/01 §8.7). This step is the evidence that replaces the missing slack. It is required before G3 may build a release slot from that build.
  * **Do** (volatile image from D3, bound in D5, board powered for at least 30 min so it is warm):
    1. Note the counters: `python host\rebuild_bridge.py watch --seconds 3 --verbose` (`counters_raw`: `rx_frames`, `rx_fcs`, `rx_err`).
    2. From the PC, send UDP at line rate to the board for 10 minutes, for example with iperf 2: `iperf -u -c <BOARD> -b 950M -l 1470 -t 600`. Then repeat for 10 minutes with 64-byte frames (`-l 18 -b 300M`). No receiver is needed: the MAC counts every frame. The PC side reports how many datagrams it sent.
    3. Read the counters again, and repeat D6 (`ping -n 100 -l 1024`, 0 % loss).
  * **Expect:**
    * `rx_fcs` and `rx_err` unchanged (0 new errors);
    * `rx_frames` increased by at least the number of datagrams the PC sent, plus ARP/ping;
    * D6 still has 0 % loss.

    `rx_fifo_drop` may rise, because unknown-port frames overflow the slow path at line rate. That is not an RX timing error.
  * **Evidence:** `evidence/b_rxh_<UTC>.json`: both counter reads, the PC's send summaries and the BUILD_ID.
  * **Stop if:** any FCS or RX error appears. Do not build a release slot. The options are then the PHY in edge-aligned RX mode (D08:15) with SDC input delays to match, or an input-stage change, followed by a rebuild.
- [ ] **D7 Release.**
  * **Do:** `python host\rebuild_bridge.py release`, then power-cycle the board.
  * **Expect:** the factory firmware runs again: UART banner and normal display traffic.

**Gate D (R2):** D1–D7 pass, D6b included when the build relies on a timing waiver. The volatile image has proven the SPI link, DHCP with the hostname, and ICMP on this board.

---

## Phase E — Flash writer (R0)

- [ ] **E1 Constants verified.** The FMC addresses, keys and bit positions in `pico_writer/writer.c` match the User Manual (from B6). The GD25Q32 SR1/SR2 bit meanings and the tSE/tPP timeouts match its data sheet.
- [ ] **E2 Load.** Build `pico_writer/`, then `picotool load -x build\mrv308_flash_writer.elf`, then `python host\flash_writer.py info`. **Expect:** `writer-1.1`, `"violations": 0`.
- [ ] **E3 Prepare the external-Flash path.**
  * **Do:** `python host\flash_writer.py hold-reset`, then power-cycle the board while the Pico stays on USB.
  * **Expect:** at the next external session, `bus_check` with `idle: true`, JEDEC `c84016` ×3, and SR1/SR2 protection bits 0.
  * **Stop if:** the bus is reported driven. A blank SL2 may pull lines; in that case use a USB-Blaster blank load as for the original dumps.
- [ ] **E4 Read-only comparison.**
  * **Do:**
    * `python host\flash_writer.py read --target x --addr 0 --len 0x400000 --out evidence\ext_read.bin`;
    * `python host\flash_writer.py read --target m --addr 0x08000000 --len 0x10000 --out evidence\mcu_read.bin`.
  * **Expect:** both identical to the backups, compared with `Get-FileHash`.
  * **Stop if:** any difference.
- [ ] **E5 R0 scratch test (R-1).**
  * **Do:** `python host\flash_writer.py r0-test --part both`. Read the plan, hand the token to the user, and re-run with `--approve <token>` only after their explicit OK.
  * **Expect:** both parts `ok`, the pattern verified, the scratch windows (GD32 0x0800F400, external 0x3FF000) back to all 0xFF, and the board booting the factory firmware afterwards.
  * **Evidence:** `evidence/flash_writer/<UTC>_r0/`.

**Gate E (R0):** E1–E5 pass. Only now may any persistent write happen, still each one approved on its own.

---

## Phase F — upper-Flash verification (ARC-05, R-2; docs/02 §2)

- [ ] **F0 Shared SPI bus levels (2026-12-04 audit, issue 6).** The writer's `X` session refused twice with `bus_driven_by_another_device` (`cs=3 sck=0 mosi=3 miso=0`), also after a cold start with the GD32 held in reset. The Pico's pull test cannot tell an external resistor from an active driver, so measure first; do not bypass the guard.
  * **Do:**
    * Board unpowered: measure the resistance from Flash /CS, SCK and SI to 3V3 and to GND, and note any resistor footprint on those nets.
    * Board powered, GD32 held in reset (`H`), FPGA unconfigured after a cold start: measure the DC level of the same three nets. Then do the same with the factory FPGA image running.
  * **Expect:** /CS and SI high through a pull-up of a few kΩ (a pull-up is a benign idle level, not a driver). SCK low through a pull-down, or driven by an FPGA pin.
  * **Decide:**
    * Only resistors found: the check may accept a line held at its resistor level. That is a reviewed code change in `pico_writer/writer.c` `x_begin()` with these measurements as evidence.
    * A line driven by the FPGA: hold the FPGA in reset/unconfigured during the session, or let the GD32 bridge the Flash. **Stop if** neither is possible.
  * The writer now releases NRST itself after a refused check; an explicit `Z` is no longer needed. MISO is reported but not required: the Pico never drives it, and the triple JEDEC read covers it.
- [ ] **F1** Run the factory firmware ≥ 1 h with normal display traffic.
- [ ] **F2** Dump 0x200000–0x3FFFFF twice: `flash_writer.py read --target x --addr 0x200000 --len 0x200000 --out evidence\flash_upper_a.bin`, then the same with `_b`. **Expect:** both reads equal; **0x300000–0x3FFFFF all 0xFF**. **Stop if:** any non-FF byte in 0x300000–0x3FFFFF. The partition map must then be redrawn.
- [ ] **F3** Record the GD25Q32 status registers (SR1/SR2 are printed by the writer's `x_session`). SR3 is not read by the writer; read it only if the data sheet makes it relevant. **Evidence:** `evidence/flash_status.json`.
- [ ] **F4** Check the factory disassembly for the highest computed SPI Flash address (`analysis/MCU_annotated_disassembly.txt`) and record PB3 (/WP) behaviour.

**Gate F:** the upper 1 MiB is confirmed free.

---

## Phase G — persistent install (every write: plan → user approval → token)

**Blockers. Resolve these before G3; they are not done in the offline design:**
- [ ] **G0a Passive Serial load parameters.** Bit order and timing in `fw/fpga_load.c` (marked VERIFY) must come from the factory loader's disassembly. Without them the GD32 cannot boot the FPGA.
- [ ] **G0b Bootloader header.** Confirm from disassembly that the factory bootloader checks no header field besides the length (`host/make_package.py` copies the factory header).
- [ ] **G0c Slot/manifest tool checked.** `host/make_fpga_slot.py` ran on the factory payload on 2026-12-05 (timing gate, `--diagnostic`, `--inspect-slot`). Before G3:
  * Run it once on the factory payload with `--test-image --build-id 0xDEADBEEF --phy-tx 0x0109 --phy-rx 0x0011 --outdir build\slot_selftest`.
  * Then run `--inspect build\slot_selftest\manifest_a.bin` and `--inspect-slot build\slot_selftest\fpga_slot0.bin`.
  * Confirm that the decoded fields match `manifest_t` in `fw/store.h`. Field order and sizes must agree exactly; the C struct is packed.
  * Confirm that the `.bit` from C2 (`mrv308_rebuild_bin.bit`) starts with `ff 00 XIST ASCII Bitstream`, like the factory payload. Measured 2026-12-04 on the DHCP reference design: `design.bitgen -bin` output matches the factory payload byte for byte from the binary preamble on (`ff ff ff bd b3 ff ff 3b ...`). The only difference is the header line separator: LF from HqFPGA 3.0.5, NUL in the factory image. `-rbin` is the bit-reversed form; do not use it.

Steps:
- [ ] **G1 Images built.**
  * **Do:**
    * `make package DUMP=<verified 64 KiB dump>` in `fw/`, which self-tests the 0xD727 checksum against the factory dump;
    * `python host\make_web.py --html web\index.html --out build\web_part.bin`;
    * the FPGA slot and manifests, first install:
      ```powershell
      python host\make_fpga_slot.py --bit build\out\<UTC>\mrv308_rebuild_bin.bit --record build\out\<UTC>\build_record.json --phy-tx <D4 tx> --phy-rx <D4 rx> --outdir build\install_<UTC>
      ```
      Use the D08:11 / D08:15 values that D4 printed and that worked in D5–D6.

      If the record has `timing_accepted_with_waivers: true` rather than `timing_accepted: true`, add `--waiver-checked W-RXHOLD-1`. Add it only after D6b (B-RXH) passed on **this** build. The slot header then carries the WAIVED flag, and `/api/id` reports `fpga.img = "relw"`. Without the option the tool refuses, apart from `--diagnostic`.
  * **Evidence:** `build\install_<UTC>\install_plan.json` (image SHA-256s and the write order).
- [ ] **G2 Pre-images saved.** The writer saves `pre.bin` automatically. Confirm that E4's full dumps are archived as well.
- [ ] **G3 Writes, in this order.** Each is its own approved plan. Leave the MCU package for last, so the factory MCU keeps running until everything else is in place.
  1. FPGA slot 0: `flash_writer.py write-ext --image build\install_<UTC>\fpga_slot0.bin --addr 0x310000`.
  2. Manifest A and B: `write-ext --image ...\manifest_a.bin --addr 0x300000`, then `manifest_b.bin` to 0x301000. These are the commands in `install_plan.json`, in its order: the slot before the manifest that points at it.
  3. Web assets: `write-ext --image build\web_part.bin --addr 0x306000`.
  4. GD32 package: `flash_writer.py write-mcu --package fw\build\mrv308_rebuild_mcu.bin --backup <dump>`.

  **Expect:** every run ends `verified: Pico CRC and independent read-back match`.
- [ ] **G4 First boot.** Power-cycle the board with the USB-UART adapter on J6 (115200 8N1).
  * **Expect:**
    * the banner `MRV308_Rebuild MCU <version>`;
    * the boot log free of `boot:` errors;
    * the console `status` reporting `fpga: running`;
    * DHCP bound;
    * `http://<BOARD>/` serving the UI;
    * `/api/id` → `fpga.build` = the C2 BUILD_ID.

    After 10 min, with a DHCP lease (or the static address of a static-only configuration) and at least one page or API call answered 200, the manifest slot turns *confirmed* (`boot: trial image confirmed` on UART). `boot: manifest write failed` means the write is retried every minute.
  * **Stop if:**
    * **The board comes back as the factory firmware:** the bootloader rejected the package. Re-check G0b.
    * **The console says `no bootable FPGA image`:** check G0a or G0c, then fix them or roll back (phase Z).

**Gate G:** the product boots on its own: the Pico unplugged, the PC only on the LAN (R-3 is the formal test).

---

## Phase H — acceptance tests on the installed product

Run them roughly in this order. Each produces the evidence named in docs/04.

- [ ] **H1 Calibration first (M-3).** USB-UART on J6, bench supply, meter: `python host\cal_session.py --port <COMx> --meter "<model serial>" --board <BOARD>`. **Expect:** check-point error ≤ 50 mV; record saved; `/api/id` → `cal.version` advanced. Before this, also locate the VDDA measurement point (VERIFY on the board).
- [ ] **H2 Telemetry honesty (W-7).** `python host\check_telemetry_schema.py --board <BOARD> --samples 30` → `PASS`.
- [ ] **H3 Network (N-1…N-9, M-1).**
  * N-1 again, with the product firmware.
  * N-2…N-6 need a short-lease or test DHCP server. Capture with `dhcp_sniff.py`; renewals are only visible if this PC is the DHCP server or on a mirror port.
  * N-7: PHY read-back.
  * N-8: `python host\fuzz_frames.py --board <BOARD> --iface <nic>`. The flood is limited to 10 kpps for 10 s, and the achieved rate is reported.
  * M-1: `python host\frame_count.py --board <BOARD> --iface <nic>` → slope 1, intercept 0.
- [ ] **H4 Web (W-1…W-6).**
  * Close every other browser first.
  * W-1: HAR from a PC without Internet.
  * W-2/W-3: `python host\browser_sessions.py --board <BOARD> --minutes 30 --extra`.
  * W-5: two simultaneous starts.
  * W-6: `python host\http_abuse.py --board <BOARD>`.

  Watch for browsers pre-opening a second connection: with five browsers that can starve the sixth slot until the 30 s idle timeout.
- [ ] **H5 Time (T-1…T-5).**
  * T-1: configure the LAN NTP server.
  * T-2: `python host\time_accuracy.py --board <BOARD> --ref <NTP server> --samples 1000`.
  * T-3: `net stop w32time`, make this PC the board's NTP server, then `python host\ntp_spoof.py --board <BOARD> --iface <nic>`. KoD DENY runs last; afterwards the board stops asking this PC until it reboots.
  * T-4: stop the server for 2 h.
  * T-5: step the server by +10 min.
- [ ] **H6 Throughput (I-1…I-9, W-4, M-2, M-6).** `host\iperf_matrix.ps1 -BoardIp <BOARD> -Iperf <pinned iperf3.exe>`, the UDP stepping (I-5), then the error cases I-6…I-8. Run W-4 (five browsers during each mode) and M-2 (60 s line rate against `/api/ctr`). Publish the measured numbers whatever they are.
- [ ] **H7 Ping through the UI (P-2).** Count 100, interval 100 ms, compared with a PC capture.
- [ ] **H8 Journal (L-1…L-4).**
  * L-1: export JSON and CSV after H6.
  * L-2: 20 relay power cuts during jobs. Every interrupted job must reappear as `interrupted` (reason −2), with totals within 10 s of the cut.
  * L-3: 1100 short pings.
  * L-4: re-hash the factory, configuration and calibration areas, comparing with `flash_writer.py read` against the pre-test dumps.
- [ ] **H9 Identity and recovery.**
  * **R-6:** MAC identical over 5 reboots and a reinstall.
  * **R-3:** 10 cold boots without the Pico.
  * **R-4:** trial-slot rollback.
    * Read the manifests: `flash_writer.py read --target x --addr 0x300000 --len 0x2000 --out evidence\manifest_before.bin`.
    * Build the test image: `make_fpga_slot.py --test-image --build-id 0xDEADBEEF --bit <factory payload> --phy-tx ... --phy-rx ... --current evidence\manifest_before.bin --outdir build\r4`.
    * Write it per its plan and power-cycle.
    * **Expect:** UART `boot: FPGA did not answer…`, the confirmed slot boots in the same power-up, and `--inspect` of a new manifest read shows the test slot `failed`.
  * **Before any later FPGA update:** read the manifests again and pass them as `--current`, so the tool targets the slot the board is *not* running.
- [ ] **H10 Endurance (docs/04 §9).** Overnight: five browsers, NTP, one iperf3 test every 5 min with modes alternating, DHCP lease 10 min.
- [ ] **H11 Factory rollback (R-5), last and supervised.** It replaces the installed MCU application. Use the console `factory-rollback CONFIRM` and observe that the factory MCU and FPGA run again. Then reinstall with G3 step 4 if the product is to stay.

---

## Phase Z — rollback quick reference

| Situation | Action |
|---|---|
| Volatile test misbehaves | `rebuild_bridge.py release`, power-cycle → factory firmware |
| FPGA SRAM must be restored without the MCU | `jtag_host.py svf --svf dumps/fpga_original_sram_restore_VERIFIED.svf --configuration-only` (Pico JTAG, verified 2026-12-04), or the OpenOCD bundle |
| New MCU application does not boot | `flash_writer.py restore-mcu --backup <verified dump>` (needs R0), power-cycle |
| Software rollback while the new firmware runs | console `factory-rollback CONFIRM` (inferred from disassembly; test once supervised, H11) |
| Rebuild data in external Flash must go | `flash_writer.py erase-ext --addr 0x300000 --len 0x100000` (the original was all 0xFF; F2 confirms) |
| Writer refuses or reports violations | stop; `flash_writer.py info`; read the evidence log; never bypass the writer |

## Open items that can change this sheet

| Item | Where | Blocks |
|---|---|---|
| Passive Serial bit order and timing | `fw/fpga_load.c` | G4 |
| Bootloader header fields beyond the length | `host/make_package.py` | G4 |
| FPGA slot + manifest image tool: run 2026-12-05 on the factory `.bit` (timing gate, header round trip; slot header is the golden vector of `test_store.c` S14); manifest layout still to confirm on the board | `host/make_fpga_slot.py` | G0c |
| JTAG burst load (Pause-DR end state, vendor burst SVF) and the integrated `rebuild-6.1` bridge: model-tested only | `pico_jtag/`, `pico_bridge6/`, `host/jtag_host.py` | D2b, D3 |
| Routing / timing closure of the release top (audit 07 finding 1) | docs/01 §8.7 | C2 |
| `[U]` GD32 registers, FMC constants | `fw/gd32f330.h`, `pico_writer/writer.c` | B6, E1 |
| GD25Q32 status bits and timings | `pico_writer/writer.c`, `fw/spiflash.c`, journal timing | E1 |
| RGMII I/O constraint values | `build/timing_release.sdc` | C3 / B-2 |
| Blank-FPGA pull-ups vs the writer's bus check | `pico_writer/writer.c` `x_begin` | E3 |
| VDDA measurement point | board | H1 |
| iperf3 protocol constants, jitter first-packet rule | `fw/iperf3_ctrl.c` | H6 |
