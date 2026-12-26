# MRV308 investigation report, 2026-12-02

The complete first-stage report is available in
[REPORT_INITIAL_STAGE_BEFORE_PICO_SWD.md](REPORT_INITIAL_STAGE_BEFORE_PICO_SWD.md).
Its original technical findings, measurements, tables and limitations are retained
there in English, rather than duplicated here.

## Subsequent Pico SWD result

Pico SWD subsequently worked with GP10=SWDIO and GP11=SWCLK. All 64 KiB of internal
MCU Flash, the bootloader and option bytes were read and saved. Read protection
was disabled; no unlock was required. The former first-stage limitation about
unavailable internal Flash is therefore superseded by
[SWD_PICO_REPORT.md](SWD_PICO_REPORT.md), which documents the full backup archive.

Current board-wide status is maintained separately in
[MRV308/AUDIT_STATUS.md](../../AUDIT_STATUS.md).
