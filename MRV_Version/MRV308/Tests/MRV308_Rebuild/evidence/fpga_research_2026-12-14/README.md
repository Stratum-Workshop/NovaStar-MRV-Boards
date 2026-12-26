# FPGA investigation, 2026-12-14 to 2026-12-15

Current result: [CPU/EBR fix](../../docs/11_CPU_EBR_Diagnostics_EN_2026-12-15.md).
Image **0x6B218499** passed ordinary autoboot: CPU_RESTARTS=0 -> 0, hostname
`MRV308_Rebuild`, MAC round trip and restoration PASS. A separate diagnostic image
passed write/read of all 24 KiB of current firmware. Timing passes without a waiver;
PHY TX=0109/RX=0011 was confirmed. Full network acceptance remains open.

- [Verified summary](cpu_fix_verified_1215.json), [verifier](verify_cpu_fix.py), [log](cpu_fix_verified_1215.log).
- [Ordinary hardware run](hardware_vendor_direct_182536/result.json), [exact trace](hardware_vendor_direct_182536/transport.jsonl).
- [Current firmware: complete 24 KiB round trip](hardware_vendor_direct_105537/result.json).
- [Original EBR initialization: full readback](hardware_vendor_direct_104211/result.json).
- [Final direct plan](direct_cpu_final_1215/clean_plan.json).

## Earlier stage: loading and RX timing

Stage report: [FPGA loading and RX timing](../../docs/10_FPGA_Fixes_EN_2026-12-15.md).
Clean direct load reached STATUS=0x002341A0, DONE=1 with 1125/1125 rows matching;
a new build passed setup/hold without a waiver. The early image still failed the
CPU/hostname gate. These baseline results remain separate from the CPU fix.
Factory configuration was restored; persistent memory was not written.

The following intermediate files remain in the local evidence archive outside Git:

- `verification_summary_1215.json`, `verify_research.py`, `verification_1215.log`.
- `fresh_build_record_1215.json`, `fresh_build_1215.log`.
- `production_clean_plan_1215.json`, exactly matching `hardware_vendor_direct_094302/transport.jsonl`; that run had clean status/correct BUILD_ID but failed the CPU gate.
- `hardware_refresh250ms_152722`, `hardware_sram_erase_152934`: unsuccessful burst workarounds.
- `hardware_vendor_direct_093104`, `hardware_vendor_direct_094144`: DONE=1 with startup-preamble error flags.
- `hardware_vendor_direct_094445`: EBR control-word experiment, CPU gate failed; excluded from the loader.
- `hardware_vendor_direct_153858`: interrupted, no final result.json. Recovery before continuation: `hardware_refresh250ms_093011`.
- `vendor_converter`: original converter/templates/output; only the regression SVF is tracked. `direct_1215_validated` came from the production helper.
- `before_1215`: pre-change snapshots of existing files.

`sealion_extracted.txt`, `rtl8211fd_extracted.txt`, `hqfpga_extracted.txt` are local
PDF search extracts. Original documents are now under `Datasheets` and the local
`Apps/HQFPGA/doc` installation. `rx_edge_*` reanalyzes the old saved route with a
corrected timing window; final figures come from the complete December 15 rebuild.
