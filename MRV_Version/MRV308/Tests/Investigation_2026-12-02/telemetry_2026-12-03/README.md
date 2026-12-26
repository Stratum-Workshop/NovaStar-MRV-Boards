# MRV308 preliminary telemetry evidence — 2026-12-03

The English Requirements.md and Preliminary_Telemetry_Report.md are the primary
documents. Requirements describe future implementation; the preliminary report
describes measurements already performed. Original bilingual archive manifests
are retained as historical records. The generator now writes only the English
report, and document validation writes fresh results under ignored test-results/.
The requested DHCP/router name is exactly `MRV308_Rebuild`; the current diagnostic
image has not yet been changed to advertise it.

## Evidence

- `telemetry_raw.jsonl`: three ADC runs and raw samples from the temporary RAM bridge.
- `telemetry_bridge.jsonl`: bridge identification, PHY accesses and status responses.
- `telemetry_summary.json`: conversions and summarized findings.
- `network_telemetry_test.json`: 1033/1033 controlled UDP echoes and counter correlation.
- `hardware_udp_exchange.json`, `restoration_result.json`, `restored_bridge_4.jsonl`:
  final restoration to bridge 4.0, current-image PHY TX=0109/RX=0011, 15/15 UDP echoes.
- `udp_check_rx_delay_0019_failed.json`: negative RX-delay check; old 0019 notes
  are superseded by the verified 0011 setting for this FPGA image.
- `documents_validation.json`: matched requirement IDs, local Markdown links and hashes.
- `SHA256SUMS.txt`: evidence files, excluding this checksum list itself.

No MCU, external or Pico Flash was written; the FPGA SRAM image was unchanged.
Current state is a powered diagnostic setup: MCU halted, NRST high, Pico USB/SPI bridge,
DHCP address 192.168.1.60 at the recorded time. Autonomous cold boot is future work.

## Reproducible sources and offline checks

`pico_telemetry/bridge.c` and `telemetry_extra.inc` implement temporary bridge 5.0.
`pico_telemetry/bridge_4_baseline.c` preserves the previous source; `bridge_4_restore.elf`
is the RAM-only bridge 4.0 restored on the Pico. The original complete bridge project
is in the neighboring `dhcp_fpga_2026-12-03` directory.

`prepare_telemetry_bridge.py` regenerates bridge 5.0 from the baseline and include.
Build in a fresh directory with CMake/Ninja, Pico SDK 2.3.0, ARM GCC 15.2.Rel1,
picotool 2.3.0, PICO_PLATFORM=rp2040 and PICO_BOARD=pico. Set PICO_SDK_PATH,
PICO_TOOLCHAIN_PATH, Python3_EXECUTABLE and picotool_DIR explicitly for the host.
PICO_NO_FLASH=1 is set by CMakeLists.txt. Saved ELF/UF2 files are in
`pico_telemetry/artifacts/`; build caches and downloaded SDKs are not included.

Use Python 3.12 for `analyze_telemetry.py` and `validate_documents.py`.
They operate offline on the saved evidence. Hardware scripts use pyserial and the
bridge's USB serial identity EEEEEEEEEEEEEEEE (tested with Python 3.8/Thonny).
Review current wiring, reset state and the leased IP before re-running any hardware
command; scripts assume the session's verified GP10/GP11 SWD and SPI wiring.
Do not run `prepare` on the active restored session. `telemetry_host.py` requires
bridge 5.0; the Pico currently runs bridge 4.0.

Returning to factory operation: release debug/SPI through the original bridge tool,
then power-cycle MRV308, following the original recovery report. The verified original
backup archives and original FPGA restore SVF have not been modified.

The GD32 reference manual was consulted from its official source; the large downloaded
PDF/text copies are omitted from this evidence bundle. Links are in the reports.
