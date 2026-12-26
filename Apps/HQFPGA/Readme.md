# HqFPGA 3.0.5

Verified synthesis, placement, routing and bitstream generation tool for SL2-12E.
The existing local distribution was moved into this directory without copying.
Executables, device databases, vendor manuals, drivers and samples are excluded
from Git. Extract your own installation here after cloning the repository.

Expected executables:

```text
Apps/HQFPGA/build/win_x64/bin/hqfpga.exe
Apps/HQFPGA/build/hqdnload/cable.exe
```

The MRV308 build script uses this location by default. Override it with `-HqFpga`
or `MRV308_HQFPGA`; the SVF converter also accepts `-Cable`.
The verified clean direct SVF workflow is described in
[Programming](../../MRV_Version/MRV308/Programming/Readme.md).

The original distribution [README](README.TXT) and [release notes](RELEASE_NOTE.TXT)
are retained. Building a design and loading it onto a board are separate operations.
