# MRV308 Rebuild status

Canonical board status: **[../../AUDIT_STATUS.md](../../AUDIT_STATUS.md)**.

Image **`0x6B218499`, 2026-12-15** passed clean direct SRAM loading, comparison of
1125 configuration rows, `STATUS=0x002341A0`, `DONE=1`, ordinary CPU autoboot without
restarts, hostname and MAC-window checks. Final build: 10490 LE / 47 EBR / 1 PLL;
setup/hold timing passes without a waiver. The current 24 KiB firmware was checked
in a separate diagnostic run and matched byte for byte to the final build.

**Full Rebuild networking and persistent installation remain unaccepted.** The old
burst path still fails. Results of the separate DHCP/UDP example apply to its image.

[Detailed report](docs/11_CPU_EBR_Diagnostics_EN_2026-12-15.md) ·
[Machine-readable summary](evidence/fpga_research_2026-12-14/cpu_fix_verified_1215.json) ·
[Historical status](docs/AUDIT_STATUS_Historical.md).
