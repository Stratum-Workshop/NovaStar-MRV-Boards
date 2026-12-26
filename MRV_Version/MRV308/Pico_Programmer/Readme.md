# Pico programmer and diagnostic tools

| Directory | Purpose |
|---|---|
| [pico_bridge6](pico_bridge6/) | **rebuild-6.2** service bridge: SWD, SPI, MDIO, JTAG and GP14 relay |
| [pico_jtag](pico_jtag/) | Original bridge-4 baseline, JTAG/relay additions, source generator and TAP model |
| [diagnostics/pico](diagnostics/pico/) | RAM GPIO observer, SPI Flash reader and SWD probe |
| [diagnostics/swd_pico](diagnostics/swd_pico/README.md) | SWD checks and MCU readout |
| [pico_writer](pico_writer/) | Experimental writer; persistent installation is not accepted yet |

Host clients tied to the Rebuild register map remain in one location:
[Tests/MRV308_Rebuild/host](../Tests/MRV308_Rebuild/host/).
Main clients: `rebuild_bridge.py`, `jtag_host.py`, `jtag_stability.py`.
Hardware Python clients require `pyserial`.

Build the RAM service bridge from the repository root after setting up the Pico SDK:

```powershell
cmake --fresh -S MRV_Version/MRV308/Pico_Programmer/pico_bridge6 `
  -B MRV_Version/MRV308/Pico_Programmer/pico_bridge6/build -G Ninja `
  -DPICO_BOARD=pico -DMRV_BRIDGE_FLASH=OFF
cmake --build MRV_Version/MRV308/Pico_Programmer/pico_bridge6/build
```

Set `PICO_SDK_PATH`, `PICO_TOOLCHAIN_PATH`, Python and `picotool_DIR` for your
installation. Verified versions are listed in [Apps](../../../Apps/Readme.md).
ELF/UF2 files and CMake caches remain local and are excluded from Git.
After moving the project, use `--fresh`: an old CMakeCache contains the previous
absolute source path. This recreates the build configuration.

Temporary execution uses `picotool load -v -x <verified ELF>` in RAM. This changes
the program running on the Pico: first verify the image type and wiring.
`MRV_BRIDGE_FLASH=ON` selects a separate Flash build for persistent installation.
The existing rebuild-6.2 Flash installation from December 14 does not need to be
repeated merely to use the bridge.

Next steps: [Programming](../Programming/Readme.md).
