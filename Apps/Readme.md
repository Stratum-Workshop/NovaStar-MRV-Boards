# Applications and dependencies

Shared tools for NovaStar MRV Boards. Existing application and compiler installations
were moved here on the same drive, without copying, and are excluded from Git.

| Tool | Verified version | Configuration |
|---|---|---|
| [HqFPGA](HQFPGA/Readme.md) | 3.0.5 | `Apps/HQFPGA/build/win_x64/bin/hqfpga.exe` |
| RISC-V GCC | xPack 15.2.0 | `MRV308_RISCV_BIN` or `Apps/Toolchains/xpack-riscv-none-elf-gcc-15.2.0-1/bin` |
| Host GCC | 16.2.0, w64devkit | Test runner `-Cc`/`-Gcc` argument or PATH |
| Arm GNU Toolchain | 15.2.Rel1 | PATH for `arm-none-eabi-gcc` |
| Icarus Verilog | 13.0 | `-IcarusBin` or PATH |
| Pico SDK / picotool | 2.3.0 | `PICO_SDK_PATH`, `PICO_TOOLCHAIN_PATH`, `picotool_DIR` |
| Python | 3.12 for offline checks | Hardware Python clients also need `pyserial` |
| PowerShell | Tested with 5.1 and 7 | PowerShell 7 is recommended for the documented commands |

Extract HqFPGA directly into `Apps/HQFPGA`, keeping its `build`, `doc`, `driver`
and `samples` directories. SDKs and compilers may be installed elsewhere: scripts
accept paths and environment variables, so global configuration is unnecessary.

`FPGA-Connection-Workbench-v4` remains available locally as a supporting application.
The connection map used during this investigation, historically named `RX708_3`,
was moved to `MRV_Version/MRV308/Pinout/MRV308.fpgamap.json`. Its internal title
`RX708 / MRV308` records its origin; check the status of each individual connection.
