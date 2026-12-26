# CPU/EBR handoff: 2026-12-15 result

## Request and result

The user requested a concise handoff and a fix for CPU traps/restarts, zero hostname
and unverified EBR operation. The fix was confirmed on hardware. Work was performed
without sub-agents; the user had not authorized delegation.

## Current verified image

- Snapshot: `fixtures/20261215_181905_cpu_hostname_final_1215`.
- BUILD_ID **0x6B218499**, 10490/12032 LE, 47/48 EBR, 1 PLL.
- No-waiver timing: sys125 +492/+90 ps, sys62 +525/+264, rx0 +479/+76.
- Native run: evidence/fpga_research_2026-12-14/hardware_vendor_direct_182536.
- Ordinary autoboot, no probe port/SPI code upload: CPU_RESTARTS=0 -> 0, hostname MRV308_Rebuild, default MAC 024D52560308, test 02AA12345678 and restoration PASS.
- Clean direct SRAM STATUS=002341A0, DONE=1; 1125 rows compared, 20 EBR packets/2560 words transmitted. Exact plan/trace/provenance pass verify_cpu_fix.py.
- All 24 KiB of NEW firmware separately written/read (6144 words) and CPU started through debug image hardware_vendor_direct_105537. Lane hashes match the final build. Earlier init-only run 104211 checked all 6144 OLD firmware words initialized from bitstream, without SPI upload. These are distinct forms of evidence.
- Final PHY TX0109/RX0011 matches SDC. Factory reset leaves TX0009; -PreparePhy temporarily applies/checks required bits.
- Summary: evidence/fpga_research_2026-12-14/cpu_fix_verified_1215.json.
- Main report: docs/11_CPU_EBR_Diagnostics_EN_2026-12-15.md.

## Fixes

1. build/emit_ebr9.py: explicit 9-bit EBRs for code bytes/CPU-SPI window, separate WEs, INITVAL from eight firmware lanes. The inferred design returned words from wrong addresses on hardware despite passing models. Exact vendor primitive/bitgen defect remains unknown; workaround is hardware-verified.
2. build/run_build.ps1: defaults to byte9, creates backend mrv_soc.v, retains mrv_soc_inferred.v and ebr_backend.json with input/output/generator/firmware hashes. Python comes from -Python, installed Python312 or PATH. Ordinary RTL remains the behavioral reference; inferred is required for comparisons/old diagnostic RtlDir.
3. rtl/rv32_core.v cancels mem_valid in reset, preventing stale pending ready. Old core fails the directed reset-from-probe test; fixed core passes.
4. fpga_fw/main.c publishes HOSTNAME_LEN AFTER all 32 string bytes. Old firmware scored 38/39 with vendor EBR because hostname became readable too early; new firmware 39/39.
5. tb/tb_rv32_reset.v and run_rv32_core.ps1 add stale-response reset regression.
6. Native run_experiment.ps1 enforces zero restarts, MAC round trip/restoration, full STATUS and error exit codes; -PreparePhy applies volatile settings/readback.

## Checks

- rv32_core 24306 PASS, separate reset regression PASS.
- Canonical mrv_soc 39 PASS on new firmware.
- Generated EBR9 SoC/vendor models 39 PASS in fixtures/20261215_105350_cpu_hostname_fixed_1215/tb_soc_resumed.log. mrv_soc.v/rv32_core.v hashes match final build; verifier checks this.
- emit_ebr9 4 PASS, including independent reconstruction of all 24576 INITVAL bytes.
- Direct loader 7 PASS, slot packer 8 PASS; all 78 original evidence hashes retained.
- verify_research.py labels the OLD pre-CPU-fix baseline explicitly; its cpu_acceptance=false is historical, not the current result.

## History and limits

Diagnostic variants: build/diagnostics/cpu_trap, cpu_probe, cpu_ebr9; generators in
local evidence. Original trap PC0/IR0/boot-fetch0 instead of 00005197; moving EBR
after config readback/TAP reset did not help. Small hardware EBR control passed.
Image 104328 passed ordinary CPU boot but retained old hostname ordering/TX0009;
it is not the final build. Build 105350 stopped at route round 17 without final
bit/record; only its later completed model passed. Old burst remains DONE=0;
use validated clean direct. Full DHCP/HTTP/SNTP/iperf, line-rate RX, all network
EBRs and sustained load remain unaccepted. CPU autoboot, 24 KiB code and MAC window
are the qualified milestone.

## Board and recovery

SL2-12E-8F256C, ID0C1307FD. Pico rebuild-6.2 already in Flash, historical COM23.
GP14 active-high power relay; JTAG GP18 TDO/19 TCK/20 TMS/21 TDI, 500 kHz.
Completed-run cleanup: power cycle, h, eight factory ID/status pairs (00234180),
J X, z, wait 3 s, ?, Q ?. At handoff, factory configuration restored, MCU/JTAG
released, NRST high, power on. No Flash/option-byte/Pico persistent writes in this
task. No active processes remained. Let a hardware runner finish its finally block.

## Tools and reproduction

Current repository root: E:/Projects/Tests/ControlBoardRemake. Historical task ran
before Git organization. Python runtime:
C:/Users/globi/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe.
That interpreter lacks pyserial; native runner uses .NET SerialPort, DTR/RTS=true.
HqFPGA 3.0.5 is now under Apps/HQFPGA; Icarus under Apps/Toolchains/msys2/ucrt64/bin.

Native acceptance from Rebuild: evidence/fpga_research_2026-12-14/run_experiment.ps1
-Variant vendor_direct -PlanPath <validated clean_plan.json> -Khz 500 -PreparePhy,
without debug flags for the final image. It restores factory operation rather than
leaving the new image installed.

Offline verification: verify_cpu_fix.py --build <finalbuild> --direct <direct_cpu_final_1215>
--run <hardware_vendor_direct_182536> --memory-run <hardware_vendor_direct_105537>
--out <new.json>. The script also has repository-relative defaults.
Direct SVF/plan: evidence/fpga_research_2026-12-14/direct_cpu_final_1215.
