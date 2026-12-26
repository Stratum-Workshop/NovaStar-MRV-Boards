# MRV308 Rebuild

Experimental FPGA/MCU system for [NovaStar MRV308](../../Readme.md), part of
**NovaStar-MRV-Boards**.

**Latest verified milestone: CPU/EBR, 2026-12-15, BUILD_ID `0x6B218499`.** Clean
direct JTAG SRAM loading, ordinary CPU autoboot without restarts, hostname and the
MAC-window round trip passed. Full hardware DHCP/HTTP/SNTP/iperf networking and
persistent installation remain unaccepted.

[Board status](../../AUDIT_STATUS.md),
[CPU/EBR report](docs/11_CPU_EBR_Diagnostics_EN_2026-12-15.md),
[loading instructions](../../Programming/Readme.md).

| Directory | Purpose |
|---|---|
| `rtl` | SoC/RV32, SPI and network RTL; `ref` retains the earlier architecture |
| `fpga_fw` | Soft-CPU firmware and host model |
| `fw` | GD32 application and C tests; hardware installation remains unaccepted |
| `host` | Register/SPI/JTAG clients, validators, packers and tests |
| `tb` | Directed RTL simulations |
| `build` | HqFPGA script, EBR generator, pin/SDC constraints; `out` is ignored |
| `fixtures` | Immutable verification snapshots moved from `build/out` |
| `evidence` | Selected results and raw traces required for verification |
| `web` | Web UI and mock API; a preview does not qualify hardware HTTP |
| `docs` | Architecture, plans and dated reports |

The service bridge and generator were moved without copying to
[Pico_Programmer](../../Pico_Programmer/Readme.md). Shared MAC/PLL RTL remains in
`../Investigation_2026-12-02/dhcp_fpga_2026-12-03/rtl`.
The default backend is **byte9**; `inferred` remains available for diagnosis.

Offline test commands: [Tests/Readme.md](../Readme.md).
Build with `pwsh -File build/run_build.ps1`, using local HqFPGA and RISC-V GCC.
Paths are set through `-HqFpga`/`MRV308_HQFPGA` and `MRV308_RISCV_BIN`.

The earlier [README](docs/README_Historical.md) and
[audit status](docs/AUDIT_STATUS_Historical.md) are retained as history. Their old
commands and absolute paths are not post-move operating instructions. The board
status file is the current acceptance reference.
