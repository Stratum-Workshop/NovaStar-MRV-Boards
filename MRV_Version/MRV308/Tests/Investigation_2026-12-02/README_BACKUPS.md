# MRV308 backups

Historical first-stage backup notes; see `SWD_PICO_REPORT.md` for the later direct
MCU backup. Local dumps are now under `../../Programming/Backups/original/`.

Two complete GD25Q32 reads matched; SHA-256:
`01bf5f9a97ec14ca743f339b9cc7305a4a3415c7cb698959d1b5509861fe87c0`.
Two FPGA SRAM reads matched; raw size 334125 bytes, SHA-256:
`d3bff90603ac7bc36e7a27c1e99576ec9f2110b0a5883293664c1f73e9eadf12`.
The VERIFIED SVF was hardware-tested by writing/reading all 1125 SRAM rows and
checking DONE. It does not replace the complete factory cold-boot sequence from Flash.

The MRV308_MCU_V1.1.3.0 file in the first archive is the application extracted from
external Flash, linked at 0x08000D00, not a direct MCU dump. That archive lacks the
resident bootloader, option bytes and MCU identity. Do not load it at 0x08000000.

Extracted-package boundaries are recorded in extraction_manifest.json; the full
Flash image was preserved independently of container interpretation. The Pico
backup passed picotool's built-in verification; physical Flash capacity was not
independently established. backup_manifest.json lists each archive member's size
and SHA-256. The archive was checked after creation.
