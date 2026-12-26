# NovaStar MRV Boards

Reverse engineering of **NovaStar MRV** receiver cards for use as FPGA development boards.
Git repository: **`NovaStar-MRV-Boards`**. Each board model has its own directory under
`MRV_Version`; shared applications live in `Apps`.

```text
MRV_Version/
  MRV308/
    Board Image/       board and wiring photographs
    Pinout/            pin assignments and confirmed connections
    Programming/       configuration loading, recovery and local backups
    Tests/             FPGA/MCU sources, tests and verification results
    Pico_Programmer/   Pico service bridge, SWD/JTAG and diagnostic tools
    Datasheets/        component reference documents
    Readme.md
Apps/
  HQFPGA/              HqFPGA version notes and local installation
Readme.md
AUDIT_STATUS.md
```

| Board | Status |
|---|---|
| [MRV308](MRV_Version/MRV308/Readme.md) | Pico/JTAG/SWD, a standalone DHCP/UDP example and RV32 CPU autoboot with EBR have been verified. Full Rebuild network acceptance remains open. |

Start with the board README and its `Programming` section. Volatile FPGA SRAM
loading and persistent Flash programming are separate operations. Verified results
and limitations are listed in the [MRV308 status](MRV_Version/MRV308/AUDIT_STATUS.md).

For another model, create `MRV_Version/<model>` with the same structure and its own
pinout, constraints, recovery instructions and test results. MRV308 parameters do
not automatically apply to another board model or revision.

Git contains sources, FPGA constraints, test fixtures, selected logs, photographs
and datasheets. Application installations, SDKs, compilers, backup dumps, archives
and intermediate builds remain local and are excluded by `.gitignore`.
Tool versions and setup: [Apps](Apps/Readme.md).

Project license: [EUPL v. 1.2](LICENSE). Third-party RTL retains its original
copyright and license notices beside the sources. Original capture logs,
checksum manifests and vendor documents are preserved in their source language.
