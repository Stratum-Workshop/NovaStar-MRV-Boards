# MRV308 investigation results

Historical session summary. Current repository layout and operating instructions
are in the [board README](../../Readme.md).

**Ethernet, 2026-12-03:** [first RJ/PHY check](network_2026-12-03/NETWORK_REPORT.md):
Link Up, 1000BASE-T Full Duplex; the second PHY had no link.

**Successful direct MCU readout through Pico SWD:** [SWD_PICO_REPORT.md](SWD_PICO_REPORT.md).

- Correct Pico pins: **GP10=SWDIO, GP11=SWCLK**. Reversed wiring was tested and did not work.
- All 64 KiB of internal MCU Flash were read twice and matched. Bootloader, application, option bytes, system ROM and UID were saved.
- The MCU application matched MRV308_MCU_V1.1.3.0 from external Flash byte for byte. Read protection was disabled; no unlock was performed.
- All 4 MiB of external Flash and FPGA SRAM were saved and verified during the first stage.
- **New complete archive:** `MRV308_full_backups_with_MCU_PicoSWD_20261202.zip`.
- Main MCU dumps originally lived in `dumps/mcu_pico_swd/`; they are now local under `../../Programming/Backups/original/mcu_pico_swd/`. Original checksums remain in `SHA256SUMS.txt`.

Detailed first-stage investigation: [REPORT.md](REPORT.md). The initial-stage
report is retained in `REPORT_INITIAL_STAGE_BEFORE_PICO_SWD.md`. The old
`MRV308_original_backups_20261202.zip` archive and `backup_manifest.json` describe
the stage before direct MCU readout; the new archive has a separate manifest.

At the end of this historical session, Pico ran a RAM-only SWD probe with signal
pins released as inputs. The user had fully disconnected ST-Link. MCU Flash was
neither erased nor rewritten; normal boot was checked with VTOR=0x08000D00.
