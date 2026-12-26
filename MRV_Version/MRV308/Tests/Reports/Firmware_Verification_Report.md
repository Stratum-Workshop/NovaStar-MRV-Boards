# MRV308 programming verification: SVF -> OpenOCD -> USB-Blaster

## General information

- **Board:** NovaStar MRV308.
- **FPGA:** XiST SL2-12E-8F256C, Sealion family.
- **Cable:** USB-Blaster.
- **Experiment date:** 2026-11-28.
- **Report date:** 2026-12-01.
- **Operation:** JTAG loading into FPGA SRAM, with configuration readback and comparison.

## 1. Objective

Verify that SL2-12E-8F256C on this MRV308 can be programmed through the connected
USB-Blaster using SVF and OpenOCD. Tests cover JTAG detection, instructions/TDO,
SRAM image writing, readback comparison, DONE and any obstacle preventing this
particular loading sequence.

## 2. Main result

**SRAM loading through SVF -> OpenOCD -> USB-Blaster succeeded on the tested board.**
Readback matched and DONE was set. Required changes were a local compatibility
DLL for the installed Altera driver, adaptation of exported SVF, and execution of
the entire sequence immediately after power-cycling MRV308. External Flash and
eFuse were not written.

| Check | Result |
|---|---|
| FPGA detection / configuration write / readback | Successful |
| IDCODE | 0x0C1307FD |
| Compared data | 1125 rows x 2376 bits = 2,673,000 bits |
| Executed SVF commands / SVF errors | 4553 / 0 |
| DONE / OpenOCD exit code | Set / 0 |
| SVF runtime | 10.998 s |

## 3. Bench

| Component | Tested configuration |
|---|---|
| Board / FPGA | NovaStar MRV308 / XiST SL2-12E-8F256C |
| Interface / TAP count / IR length | JTAG / 1 / 8 bits |
| Cable / VID:PID | USB-Blaster / 09FB:6001 |
| OS | Windows 10 x64 |
| Design tool | HqFPGA V3.0.5, Build 020425 |
| Converter | XiST USB Cable / downloader v4.2 |
| OpenOCD | xPack 0.12.0+dev-01850-geb6f2745b-dirty, 2025-02-07 build |

Actual TCK frequency was not independently measured.

## 4. USB-Blaster access

Quartus OpenOCD 0.11.0-R22.4 provided `aji_client`. Altera's server detected the
FPGA, but rejected further access because its device type was unknown; SVF execution
crashed. Standard xPack OpenOCD supported USB-Blaster/SVF, but its original libftdi
could not open the cable under the installed Altera driver. These findings describe
the tested tool/driver combinations and do not establish an FPGA upload lock.

A local `libftdi1.dll` exposes the libftdi subset needed by the loader and forwards
operations to the installed Altera D2XX API:
**OpenOCD -> compatibility DLL -> Altera driver -> USB-Blaster -> FPGA JTAG**.
The tested Altera DLL path and bridge compiler command are preserved in Appendix A.
The system cable driver was not replaced; helper libraries sit beside isolated OpenOCD.

| File | Purpose |
|---|---|
| `bin/openocd.exe` | Successfully used xPack executable |
| `bin/libftdi1.dll` | Local compatibility bridge |
| `bin/libusb-1.0.dll` | xPack USB library |
| `bin/libusbhost.dll` | Unchanged libusb copy for forwarded exports |
| `source/ftdi_d2xx_bridge.c` | Bridge source |
| `source/bridge.def` | Additional export definitions |

Build with MSYS2 MinGW64 first in PATH. The bridge implements only required calls,
limits VID:PID to 09FB:6001, opens device index 0 and does not select multiple
identical cables by serial number. Its Altera library path is specific to the
verified PC; another installation may require editing that path and rebuilding.

## 5. Test design and SVF export

The minimal `probe` drives no user I/O: an inout pad is assigned high impedance.
It tests configuration writing/readback without driving unidentified board nets
and does not implement NovaStar receiver-card functions. Original RTL and the
HqFPGA setup/analyze/synthesize/map/pack/place/route/report/bitgen sequence are in
Appendix A. `source/build_probe.tcl` retains experimental path
`E:/workspace/hqfpga_probe`; adjust it to the source location when rebuilding.

Downloader v4.2 converted `probe.bit` with `--CovertFile`, whose spelling is the
actual utility interface. Direct `xist_bit2svf` export was also examined; its
LOOP/ENDLOOP commands and frequency setting were incompatible with this player/
adapter arrangement. The successful test used adapted downloader output.

## 6. SVF adaptations

| Part | Change |
|---|---|
| IDCODE check | Correct duplicated TDO label to TDI for scan input |
| TAP end states | Explicit ENDIR IDLE and ENDDR IDLE |
| Startup | Remove preliminary REFRESH 0x79 and initial burst preamble |
| Programming entry | One ISC entry immediately after board power-on |
| Before SRAM erase | Add RUNTEST IDLE 400 TCK 1.00E-002 SEC |
| Configuration data | Keep every one of the 1125 rows |
| Readback | Keep every row's TDO comparison |
| Completion | Add explicit DONE comparison |

The complete final sequence is verified. Individual modifications were not isolated
by separate successful experiments; REFRESH removal is not a universal requirement
for all Sealion devices or downloader versions.

| Instruction | Use in this converter sequence |
|---|---|
| 0xE0 | Read IDCODE |
| 0xC6 | ISC ENABLE |
| 0xF0 | Check BUSY |
| 0x22 / 0x20 | Write / read CONTROL |
| 0x0E with SDR 01 | SRAM erase |
| 0x24 | Erase-completion check |
| 0x46 | Initialize configuration address |
| 0x82 | Sequential configuration-row write |
| 0x6A | Sequential configuration-row comparison |
| 0x5E | PROGRAM DONE |
| 0x26 | ISC DISABLE |
| 0x3C | Status/DONE read |
| 0xFF | BYPASS |

## 7. Actual transport checks

Correct IDCODE 0x0C1307FD was read. A deliberately wrong expectation 0x0C1307FC
produced the exact TDO mismatch retained in Appendix A, proving OpenOCD received
real TDO and enforced comparison.

| Stage | Observation |
|---|---|
| Fresh board power-on | STATUS=0x00234180 |
| First ISC entry | STATUS=0x00234F90 |
| CONTROL in ISC | 0x40000000 |
| BUSY | 0 |
| ISC exit | STATUS=0x002341A0 |

After an independent ISC entry/exit, repeating the sequence in the same session
no longer gave the previous CONTROL access. Board power cycling restored the
starting state. Successful loading therefore ran immediately after a board power
cycle, without separate preliminary ISC entry/exit. Reconnecting only USB-Blaster
does not power-cycle the FPGA. The exact internal cause and full security-register
semantics were not established.

## 8. Successful loading

After power cycling: check IDCODE; enter programming; check control registers;
erase SRAM; write 1125 rows; read/compare all 1125; finish programming/exit ISC;
check DONE; reread IDCODE. Appendix A retains the actual log:
4553 commands, zero SVF errors, 10.998 s, STATUS=002341a0, IDCODE=0c1307fd,
SRAM_FULL_READBACK_AND_DONE_PASSED, OPENOCD_EXIT=0.
Neither `-ignore_error` nor `-nil` was used. TDO comparisons were performed and
affected the result.

## 9. Observed messages and failures

| Message / result | Meaning in this experiment |
|---|---|
| `The specified debug interface was not found (usb_blaster)` | Quartus OpenOCD lacked a direct driver for this adapter |
| `Cannot activate tap ... because we don't know what type it is` | Tested AJI path could not perform the required operations on this FPGA |
| `unable to open ftdi device: usb_open() failed` | Original xPack/libftdi path could not open the cable under Altera's driver |
| `READ = 0xffffffff`, `WANT = 0x40000000` | Failed sequence did not obtain expected CONTROL |
| DONE unset after burst | That burst sequence did not finish configuration |
| `Error: unable to get latency timer` | FT_GetLatencyTimer returned FT_STATUS=4; also occurred in the successful run |

Latency-timer read failure did not prevent successful transport on this bench.
Timer setting, USB reads/writes and final comparison worked. **Zero errors refers
to SVF execution**: startup still contained an Error-prefixed latency message.
TDO mismatch, missing DONE or nonzero exit means a failed attempt.

## 10. Limits of protection-related conclusions

New SRAM loading and comparison were permitted without a password or protection
removal. Readback policy for the original NovaStar image, external Flash writing
and permanent eFuse/OTP restrictions were not established by this test. No obstacle
blocked this particular verified SRAM-loading sequence; this does not characterize
every protection mechanism. `Readback: Off` and `Security: Off` in generated
probe.bit describe that test file, not factory NovaStar firmware settings.

## 11. Repetition

Historical working package: `MRV308_SVF_OpenOCD_verified.zip`.
Extract it, verify the Altera usbblstr64.dll path, connect the known JTAG wiring,
power MRV308 off for several seconds then on, and immediately run the complete
load without a separate ISC probe. Use the package's own bin/openocd.exe, not an
unrelated executable from PATH. Wrapper, direct command, TAP parameters and SVF
catch expression are retained in Appendix A.

Success: SVF_RESULT=0, 4553 commands with 0 errors,
SRAM_FULL_READBACK_AND_DONE_PASSED, process exit 0. The wrapper saves last_run.log.
Hardware used original program_coldstart.cfg. Later relative-path run.ps1/run.cfg
were syntax-checked, not separately hardware-rerun. The SVF and loader binaries
are the exact successful versions.

Verified `mrv308_sram_test.svf`: 2,199,608 bytes, 4553 commands, SHA-256
`AE4E77DFA96FD8CB8A609C44464AE8618E569786BD2A42513E4816D0AD092CAA`.
The hash covers exact bytes, including line endings; its PowerShell check is below.

## 12. Package contents

README.md; mrv308_sram_test.svf; run.cfg/run.ps1; local bin/ runtime;
source/probe.v, probe.bit, build_probe.tcl, ftdi_d2xx_bridge.c, bridge.def;
source/program_coldstart.log, fresh_power.log, protection_probe.log; licenses/.
The three logs respectively record successful loading, fresh-power registers and
ISC entry/exit diagnostics. Sources, scripts and license notices are retained.

## 13. Scope

The experiment verifies transport, writing and comparison of a minimal image on
one board. It does not qualify HUB75 output control, SDRAM, Ethernet, sustained
functional operation, nonvolatile configuration programming, portability to
another PC or every protection/reprogramming mode. Successful testing used the
blank SRAM design. External Flash and eFuse were unchanged; power cycling restored
the original card state. FPGA contents were not reread on the report-writing date.

## Appendix A: original commands and log excerpts

The following command/log blocks are preserved byte-for-byte as text from the
original report; environment-specific paths describe that bench.

### Altera D2XX library path

```text
E:\Quartus_Prime_Lite_25.1\quartus\drivers\usb-blaster\x64\usbblstr64.dll
```

### Compatibility DLL build

```text
gcc -shared -O2 -static-libgcc -o libftdi1.dll ftdi_d2xx_bridge.c bridge.def
```

### Minimal high-impedance RTL

```verilog
module probe(inout pad);
    assign pad = 1'bz;
endmodule
```

### HqFPGA build sequence

```tcl
dv.setup SEALION SL2-12E-8F256C
design.analyze probe.v
design.rtlsyn
design.tdomap
design.pack
design.place
design.route
nl.report
design.bitgen probe.bit
```

### Original experiment directory

```text
E:/workspace/hqfpga_probe
```

### Downloader SVF conversion

```text
cable.exe --CovertFile probe.bit --bit2BurstAndsvf --out normal
```

### Corrected IDCODE scan

```text
SIR 8 TDI (E0);
SDR 32 TDI (00000000)
       TDO (0C1307FD)
       MASK (FFFFFFFF);
```

### TAP end states

```text
ENDIR IDLE;
ENDDR IDLE;
```

### Pre-erase delay

```text
RUNTEST IDLE 400 TCK 1.00E-002 SEC;
```

### DONE comparison

```text
SIR 8 TDI (3C);
SDR 32 TDI (00000000)
       TDO (00000100)
       MASK (00000100);
SIR 8 TDI (FF);
```

### Read IDCODE

```text
0x0C1307FD
```

### Deliberately wrong expectation

```text
0x0C1307FC
```

### Expected negative-test output

```text
Error: tdo check error at line 7
Error:     READ = 0xc1307fd
Error:     WANT = 0xc1307fc
Error:     MASK = 0xffffffff
svf file programmed failed
```

### Successful hardware log

```text
STATUS_BEFORE_COLDSTART=00234180
SVF_RESULT=0
SVF_DETAIL=

Time used: 0m10s998ms
svf file programmed successfully for 4553 commands with 0 errors

STATUS_AFTER_COLDSTART=002341a0
IDCODE_AFTER_COLDSTART=0c1307fd
SRAM_FULL_READBACK_AND_DONE_PASSED

OPENOCD_EXIT=0
```

### Historical package name

```text
MRV308_SVF_OpenOCD_verified.zip
```

### PowerShell wrapper

```powershell
& '.\run.ps1'
```

### Direct OpenOCD command

```powershell
& '.\bin\openocd.exe' -f '.\run.cfg'
```

### TAP setup

```tcl
adapter driver usb_blaster
reset_config none
jtag newtap sl2 tap -irlen 8 -expected-id 0x0c1307fd
init
```

### SVF exception handling

```tcl
set result [catch {svf $svf_file -quiet -progress} detail]
```

### Exact-file SHA-256 check

```powershell
(Get-FileHash '.\mrv308_sram_test.svf' -Algorithm SHA256).Hash
```
