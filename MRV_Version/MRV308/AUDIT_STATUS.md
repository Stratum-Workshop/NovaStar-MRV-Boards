# MRV308 acceptance status

Latest hardware result: **2026-12-15**, BUILD_ID **`0x6B218499`**.
This supersedes the earlier CPU failure / zero-hostname result.

| Area | Verified result |
|---|---|
| JTAG / Pico rebuild-6.2 | 5120 ID/STATUS pairs, 5,767,168 BYPASS bits and four complete readbacks without errors, with direct wiring and a halted MCU |
| Clean direct SRAM loader | `STATUS=0x002341A0`, `DONE=1`, 1125/1125 rows compared; the loader plan matches the hardware trace exactly |
| CPU/EBR | Ordinary autoboot; `CPU_RESTARTS=0 -> 0`; hostname `MRV308_Rebuild`; test MAC read back and original MAC restored |
| Code memory | All 24 KiB of the current firmware separately written/read in a diagnostic image; an earlier init-only run checked the original EBR initialization |
| Final FPGA build | 10490/12032 LE, 47/48 EBR, 1 PLL; positive setup/hold slack, no timing waiver |
| PHY | Verified TX `0x0109`, RX `0x0011`, matching the SDC timing profile |
| Separate DHCP/UDP design, 2026-12-03 | Router DHCP lease, ARP/UDP echo; later 1033/1033 controlled echoes. This is a separate image |
| Models and tests | 20/20 suites on 2026-12-14; later RV32 24306 checks, reset regression, SoC 39, generated EBR SoC 39, EBR generator 4, direct loader 7 and slot packer 8: PASS |

Still open: full Rebuild hardware networking (DHCP/HTTP/SNTP/iperf), all network
EBR buffers, line-rate RX, sustained load and persistent installation.
The former vendor burst path remains unsuccessful; use **clean direct**.
`Pin_Control_Test` verifies observer preparation, not FPGA control of the four outputs.
The experimental Flash writer is not an accepted installer.

The final completed run restored the factory configuration and released MCU/JTAG.
No persistent memory was written during the CPU/EBR runs. Installing rebuild-6.2
in the Pico's own Flash was a separate, previously completed task on 2026-12-14.

Evidence:

- [Detailed CPU/EBR report](Tests/MRV308_Rebuild/docs/11_CPU_EBR_Diagnostics_EN_2026-12-15.md).
- [Machine-readable summary](Tests/MRV308_Rebuild/evidence/fpga_research_2026-12-14/cpu_fix_verified_1215.json).
- [Final hardware result](Tests/MRV308_Rebuild/evidence/fpga_research_2026-12-14/hardware_vendor_direct_182536/result.json).
- [Build record](Tests/MRV308_Rebuild/fixtures/20261215_181905_cpu_hostname_final_1215/build_record.json).
- [Offline verification](Tests/Readme.md).

Reports from December 4-14 are historical. Their earlier CPU failures and negative
timing slack do not describe the final image. Repository organization and translation
do not constitute new board tests.
