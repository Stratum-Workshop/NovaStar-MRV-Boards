# Verification after repository organization

Offline checks were repeated from the new NovaStar-MRV-Boards structure on
2026-12-26. Existing project files were moved; no second project tree was created.
This work made no new board connection, FPGA load or Flash write.

| Check | Result |
|---|---|
| 10 GD32 C suites | 2164 checks, PASS |
| RISC-V firmware host model | 150 checks, PASS |
| SPI / ICMP / DHCP RTL | All 3 suites PASS |
| TCP RTL | PASS |
| Fast-path RTL | PASS |
| RV32 core and reset regression | PASS |
| SoC with freshly built RISC-V firmware | 39 checks, PASS |
| Pico TAP model | PASS |
| Host burst model | PASS; model result, not hardware burst acceptance |
| EBR9 generator | 4 tests, PASS |
| Clean direct loader | 7 tests, PASS |
| FPGA slot packer | 8 tests, PASS |
| Saved hardware CPU/EBR evidence | PASS: hashes, exact JTAG trace, CPU/hostname/MAC and 24 KiB firmware |

PowerShell used `-ExecutionPolicy Bypass` only for child processes; permanent
Windows policy was unchanged. Existing C formatting and RTL timescale warnings
remain, with no failed checks.

Reproduction: [Readme.md](Readme.md). Hardware limitations and open work are
listed separately in [AUDIT_STATUS](../AUDIT_STATUS.md).

## English-language migration checks

- 58 Markdown documents contain English text, balanced code fences and valid public repository links.
- The English-only telemetry generator and validator pass; all 54 requirement identifiers are unique and saved 1033/1033 UDP evidence/restoration checks still pass.
- All 82 Python files parse; the translated pinout JavaScript passes Node syntax checking and retains the original DOM identifiers and electrical pin assignments.
- Offline CPU/EBR verification still passes, including exact JTAG trace/build provenance and the current 24 KiB firmware round trip.
- 584 protected source, capture, firmware, checksum, vendor-notice and renamed PDF files have unchanged content. Of these, 533 match Git byte for byte; 51 retain pre-existing checkout line-ending differences and have no Git diff.
- Original raw records, manifests and third-party notices retain their source-language text. Human-authored documentation and UI annotations use English.
