# Audit status — 2026-12-15

Full direct SRAM/EBR loading now reaches **STATUS 0x002341A0, DONE=1**, with all
1125 configuration rows verified. The startup burst prefix was removed. The production
loader's complete 9227-command plan matches the recorded hardware transcript.

Fresh build **0x6B21099F**, 10577 LE / 45 EBR, passes setup and hold in every domain:
rx0 **+456 / +121 ps**, TX skew 0. No waiver is used. D08:15=0x0011 clears RX delay
bit 3; the old SDC incorrectly assumed the delay enabled. New records bind the PHY
delay mode to timing, and the slot packer rejects an incompatible PHY setting.

**Functional acceptance is still open:** MAGIC/BUILD_ID read correctly after startup,
but the soft CPU repeatedly traps/restarts, the hostname is zero, and the RAM-window
round trip fails. Sending all EBR words is not proof of correct execution. No new DHCP,
HTTP or iperf acceptance is claimed. Factory configuration was restored after each
completed attempt; the MCU is released and power is on. No persistent write was issued.

[Fixes, reproduction and evidence](10_FPGA_Fixes_EN_2026-12-15.md).

## Historical results from 2026-12-14

Latest [test run](../evidence/test_run_2026-12-14_175816/README.md): 20/20 suites passed;
the fresh FPGA build routes at 10573 LE / 45 EBR, with positive internal setup slack
and RX hold -619 ps covered only by W-RXHOLD-1 (B-RXH remains unperformed).
Both release_w3 and the fresh image still fail vendor burst with STATUS 0x068340A0,
DONE=0 after a qualified JTAG link test. Full EBR/CPU/network acceptance remains open.

Offline fixes and verification (local archive: `../evidence/fixes_2026-12-14/README.md`): TCP runner now
passes under PowerShell 5.1 and 7; build metadata and timing-waiver compatibility are
corrected; JTAG failures retain their original error and independently attempt pin release.
GD32 tests, TCP simulation, burst-model regressions, report-writer replay and packaging
checks passed. This follow-up made no board connection or persistent write.

## Earlier bench history

Later JTAG follow-up: **direct wiring + halted GD32 passed 5120 ID/STATUS pairs,
5,767,168 BYPASS bits and four complete factory readbacks without errors**, including
three GP14 relay cycles. rebuild-6.2 is installed in Pico Flash. Running-MCU JTAG still
has residual errors; the supported configuration workflow requires MCU halt.
See [JTAG stability report](09_JTAG_Stability_EN_2026-12-14.md).
The audit results below remain historical; no new burst/EBR or network acceptance is claimed.

20/20 model/test suites PASS: 18 main suites (GD32 2164 checks), plus Pico TAP and host burst models.
GD32 application links; stack reserve 1796 B (required 1536 B).
Fresh complete FPGA build routes at 10579/12032 LE and 45/48 EBR.
Fresh timing fails: sys62 setup -243 ps, rx0 hold -619 ps. Supplied release_w3 has better internal timing but requires the unperformed B-RXH board test.
Pico JTAG and Pause-DR pass short checks, but ID/status and long readback remain unreliable.
Vendor Pause-DR burst, experimental continuous burst, and a clean-power-on vendor burst all end with status 0x068340A0, DONE=0.
Full EBR/CPU loading and new DHCP/HTTP/SNTP/iperf hardware acceptance remain open. No persistent install was performed.
New raw FPGA dumps are not verified restore images; see UNVERIFIED_READBACKS.md.
No nonvolatile memory was written. Pico Flash before/after 2 MiB reads match.
After the final user power cycle, factory DONE=1 and a running GD32 were observed; debug and JTAG outputs released. JTAG itself remains unqualified.

[English report](08_Audit_EN_2026-12-14.md) · [English report](08_Audit_EN_2026-12-14.md) · Evidence (local archive: `../evidence/audit_2026-12-14/README.md`).
