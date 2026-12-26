# MRV308 tests

| Directory | Contents and status |
|---|---|
| [MRV308_Rebuild](MRV308_Rebuild/README.md) | RTL, MCU/RV32 firmware, Web UI and models; CPU/EBR verified on hardware, full networking still open |
| [DHCP/UDP](Investigation_2026-12-02/dhcp_fpga_2026-12-03/DHCP_ETHERNET_REPORT.md) | Separate hardware-verified example from 2026-12-03 |
| [Telemetry](Investigation_2026-12-02/telemetry_2026-12-03/README.md) | ADC/PHY measurements and controlled UDP traffic |
| [Pin_Control_Test](Pin_Control_Test/README.md) | Observer verified; FPGA output test not completed |
| [Reports](Reports/) | Early reports and investigation history |

Board-wide status: [AUDIT_STATUS](../AUDIT_STATUS.md). A model's PASS result does
not automatically qualify the complete system on hardware.
Post-move results: [REPOSITORY_VALIDATION.md](REPOSITORY_VALIDATION.md).

## Offline checks from the repository root

Use Python 3.12. These Python checks do not need `pyserial` or a connected board:

```powershell
$rebuild = Resolve-Path MRV_Version/MRV308/Tests/MRV308_Rebuild
python -B "$rebuild/build/test_emit_ebr9.py"
python -B "$rebuild/host/test_jtag_direct.py"
python -B "$rebuild/host/test_make_fpga_slot.py"
python -B "$rebuild/host/test_jtag_burst.py"
python -B "$rebuild/evidence/fpga_research_2026-12-14/verify_cpu_fix.py" `
  --out "$env:TEMP/mrv308_cpu_verification.json"
```

CPU verification uses immutable build snapshots in `fixtures` and raw hardware
JSONL traces. It compares hashes, the JTAG plan, readback data, firmware memory and
functional results without contacting hardware. Original absolute paths in build
records retain provenance; the verifier resolves inputs within this repository.

C and RTL tests need [compilers and Icarus](../../../Apps/Readme.md):

```powershell
pwsh -File "$rebuild/fw/test/run_tests.ps1" -Cc gcc
pwsh -File "$rebuild/fpga_fw/test/run_host_tests.ps1" -Gcc gcc
pwsh -File "$rebuild/tb/run_unit_tbs.ps1" -IcarusBin C:/iverilog/bin
pwsh -File "$rebuild/tb/run_tcp_engine.ps1" -IcarusBin C:/iverilog/bin
pwsh -File "$rebuild/tb/run_fast_path.ps1" -IcarusBin C:/iverilog/bin
pwsh -File "$rebuild/tb/run_rv32_core.ps1" -IcarusBin C:/iverilog/bin
pwsh -File "$rebuild/tb/run_mrv_soc.ps1" -IcarusBin C:/iverilog/bin
```

The last test builds RISC-V firmware; set `MRV308_RISCV_BIN` or install the toolchain
at the expected location. The `fpga_fw` C runner generates its busy503 header from
the text source, without a prior FPGA build. New test outputs and logs are ignored.
If Windows requires signed scripts, use
`pwsh -NoProfile -ExecutionPolicy Bypass -File ...` for the reviewed local script.
This applies only to the child process and leaves system policy unchanged.

Full FPGA builds use `MRV308_Rebuild/build/run_build.ps1`, HqFPGA, the compatible
RTL from the adjacent DHCP project, and the `byte9` backend. The saved
`fixtures/20261215_105350_cpu_hostname_fixed_1215` directory qualifies a completed
model check, not successful routing of that interrupted intermediate build.
