# MRV308 Rebuild repeat testing, 2026-12-14

Historical run: 20/20 test/model suites passed. Hardware acceptance failed because
vendor burst ended at DONE=0 for both supplied release_w3 and the fresh image.
Factory configuration was restored, MCU released and power left on. Persistent
memory was not written. Later CPU/EBR acceptance is recorded separately in the
[board status](../../../../AUDIT_STATUS.md).

## Source tests

Everything was rebuilt before execution: host GCC 16.2.0, Arm GCC 15.2.1, RISC-V
GCC 15.2.0, Icarus 13.0, Python 3.8.10. Exact versions: tools.txt.

| Suite | Checks | Result |
|---|---:|---|
| test_sntp | 199 | PASS |
| test_journal | 218 | PASS |
| test_store | 95 | PASS |
| test_recovery | 63 | PASS |
| test_calib | 55 | PASS |
| test_http | 267 | PASS |
| test_telemetry | 664 | PASS |
| test_iperf3 | 387 | PASS |
| test_jobs | 124 | PASS |
| test_main | 92 | PASS |
| test_fw | 150 | PASS |
| tb_spi_regs_slave | scenarios | PASS |
| tb_icmp_engine | scenarios | PASS |
| tb_dhcp_client | scenarios | PASS |
| tb_tcp_engine | 1001 | PASS |
| tb_fast_path | 362 | PASS |
| tb_rv32_core | 24306 | PASS |
| tb_mrv_soc | 39 | PASS |
| test_jtag_extra | scenarios | PASS |
| test_jtag_burst | scenarios | PASS |

GD32: **2164 checks**, zero failures. **28022 numbered checks** in total, plus
SPI/ICMP/DHCP scenarios and JTAG models.

## Builds and packaging

- GD32: application 54848/60160 bytes; stack reserve **1796 bytes**, requirement 1536. app.elf/app.map/app.bin, gd32_build.log, gd32_size.txt. Test FW_BUILD=0; not installed.
- RISC-V: code 17864 bytes, BSS 1412; eight EBR lane files generated, riscv_build.log.
- Web: HTML 44468 bytes, gzip 15322, image 16384/40960. CRC-32C, gzip and padding checked; web_part.bin/make_web.log.
- MCU package: 62464 bytes; binary and Intel HEX matched, markers/checksum checked; packer passed factory-dump control. mrv308_rebuild_mcu.bin/.hex, make_package.log.
- 577/577 SHA256SUMS files matched: backup_verify.json. Syntax of 20 Python files checked.

## Fresh FPGA build

Original path build/out/20261214_145940_test_run_1214; the bitstream regression
fixture is now under fixtures. BUILD_ID **0x6B20045C**. All HqFPGA steps completed,
routing finished: **10573/12032 LE, 45/48 EBR**, 324 EBR initialization lines.
Source/lane hashes matched the build record.

| Domain | Setup WNS, ps | Hold WNS, ps |
|---|---:|---:|
| ref25 | 38991 | 514 |
| sys125 | 151 | 124 |
| sys62 | 630 | 391 |
| rx0 | 511 | -619 |

TX skew 0 ps. timing_accepted=false, timing_accepted_with_waivers=true: RX hold
-619 ps requires W-RXHOLD-1. Mandatory B-RXH hardware test was not performed, and
no release slot was created. Original files: fresh_build_record.json,
fresh_route_report.txt, fpga_build_runner.log.

## Connected board

1. Initial qualification: 512/512 correct IDCODEs, error-free BYPASS, but STATUS=0x002352A0/DONE=0. All 512 factory-status comparisons failed, so configuration readout correctly stopped. Initial-state cause unknown. jtag_qualification.json/.jsonl/.log.
2. After GP14 power cycle: 512 ID/STATUS pairs and 524288 Pause-DR BYPASS bits at 10/100/500/1000 kHz without errors. All 1125 readback rows matched factory reference, SHA-256 `d3bff90603ac7bc36e7a27c1e99576ec9f2110b0a5883293664c1f73e9eadf12`. jtag_after_power_cycle artifacts.
3. Supplied release_w3: new power cycle, MCU halt, eight factory ID/status pairs verified. Vendor burst at 100 kHz executed **1499/1499 commands, 1478 lines, 2841864 bits**, including 324 EBR lines; **STATUS=0x068340a0, DONE=0**. vendor_burst_result.json, volatile_transport.jsonl, volatile_summary.json.
4. Fresh image: separate power cycle/same qualification, then vendor burst at 100 kHz. Same counts and **STATUS=0x068340a0, DONE=0**; fresh_image/vendor_burst_result.json and volatile trace/summary.

Hardware EBR/CPU, DHCP, new HTTP/SNTP/telemetry and iperf3 checks were not run after
DONE failure. Passing burst simulation does not establish hardware behavior.
This run did not determine the root cause of loading failure.

## Final state

After the final attempt: power off 1 s, on, wait 3 s. Under halted MCU, eight
ID/status pairs again returned 0x0C1307FD/0x00234180, DONE=1. JTAG outputs, debug
catch and MCU were released. Final bridge halted=false, nrst_low=false, GP14 on=true.
Pico remained rebuild-6.2 Flash. No GD32/external/Pico Flash or option-byte write
commands were issued; AIRCR software resets were not used.

## Run notes

- At this historical run, Windows PowerShell 5.1 lost BUSY_ROM macro quoting in run_tcp_engine.ps1, causing compilation failure. PowerShell 7.7.0 passed without RTL changes. Both logs were retained: rtl_tcp_runner.log/rtl_tcp_pwsh_runner.log. A later source fix addressed quoting.
- Execution-policy changes applied only to child PowerShell processes, not permanent Windows policy.
- Existing GCC test-code formatting and Icarus timescale warnings remained; no assertion failures. GD32 target build had no warnings.
- Older documentation omitted _read1 from the factory MCU dump filename. The verified GD32F330G8U6_internal_flash_08000000_64KiB_read1.bin was used.
- This run did not edit working sources; it created evidence/build outputs. The directory was not yet a Git repository at that date.

Full machine summary: summary.json. Historical reproduction helpers:
verify_offline.py, run_volatile.py, make_report.py; complete board commands/replies
were saved in JSONL. Only selected evidence is tracked; intermediate build files
remain in the local archive.
