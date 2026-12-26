# MRV308: preparation for the four-line JH5 test

Date: 2026-11-28, Moscow time. This is a historical session report.

## Work actually completed

- USB-Blaster access to SL2-12E-8F256C was confirmed: IDCODE `0x0C1307FD`, pre-test status `0x002341A0`.
- Pico was initially found on COM23. Its Flash contained `q4e16v8_6_pico`, printing `Q4E16V8.6 grayscale test: 6-bit gamma ramp, all columns lit`.
- A 16,777,216-byte Pico Flash dump passed picotool's built-in verification (`OK`). All 90 blocks of the known original Q4E16V8.6 UF2 matched the dump.
- The C observer was built with Pico SDK 2.3.0 and `PICO_NO_FLASH=1`. Every UF2 block was checked to target RAM only: `0x20000000`-`0x20007F00`.
- The ELF was loaded into RAM and verified (`OK`); the observer was not written to Flash.
- The observer appeared on COM24 with USB serial `EEEEEEEEEEEEEEEE`.
- GPIO10-13 were inputs without pulls. All four stayed low for five seconds, with no detected edges. Raw data: `pico_baseline.log`.
- `fpga/gpio_test.v`, a four-frequency test-signal generator, was prepared and passed synthesis.

**FPGA control of these outputs has not been tested. The new GPIO design was not
loaded into the FPGA.** Zero activity at Pico inputs does not prove that every wire
or level shifter works: no controlled test signal has been generated yet.

## User-confirmed connections

| JH5 signal | Pico input | FPGA BGA ball |
|---|---|---|
| HLAT5 | GPIO10 | Unknown |
| HD3 | GPIO11 | Unknown |
| HB3 | GPIO12 | Unknown |
| HE3 | GPIO13 | Unknown |

Connections pass through the user's level shifter. Available photographs mainly
show JTAG, not the complete JH5-to-FPGA routes. Connector documents did not establish
the corresponding FPGA BGA balls.

## Work required to finish

Obtain four reliable `JH5 signal -> FPGA BGA256 ball` mappings or the original
schematic. Clear photographs of both board sides, JH5, buffers and FPGA can identify
accessible continuity-test points.

For a buffered signal, establish both JH5-to-buffer-output and the matching
buffer-input-to-FPGA connection. Perform continuity tests with board power off and
all external signal sources disconnected. Tracing only to the buffer output does
not identify the FPGA ball.

Without this map, automatic compiler pin assignment would test unrelated board
nets. Therefore `fpga/build.tcl` stops with `PIN_MAP_REQUIRED` while entries in
`fpga/pinmap.tcl` are blank.

After establishing the routing:

1. Enter the four BGA balls in `fpga/pinmap.tcl` and verify their bank electrical standards.
2. Run placement, routing and SRAM image generation.
3. Export/adapt SVF using the verified `Programming/SVF_OpenOCD_Test` procedure.
4. Confirm Pico is still running the input observer, then load the FPGA after a board power cycle.
5. Check the four frequencies have ratios 1:2:4:8. At a nominal 2.03 MHz internal oscillator, expected rates are approximately 0.97, 1.94, 3.87 and 7.74 Hz. The actual oscillator frequency was not measured.

## Restart the observer

The observer is temporary. Power-cycling Pico restarts the previous Q4E16V8.6
Flash program, which uses GPIO11-13 as outputs. Reload and verify the RAM observer
before further FPGA tests.

Historical tested-PC commands:

```powershell
& 'C:/Users/globi/.pico-sdk/picotool/2.3.0/picotool/picotool.exe' reboot -u -f
& 'C:/Users/globi/.pico-sdk/picotool/2.3.0/picotool/picotool.exe' load -v -x './pico/mrv308_pin_observer.elf'
& 'E:/Thonny/python.exe' './capture_pico.py' --seconds 5
```

On this PC, `picotool info -a` crashed while reading old firmware metadata. Flash
backup and RAM loading succeeded and passed verification. Do not rely on a saved
COM port number; the RAM image uses USB serial `EEEEEEEEEEEEEEEE`.

The observer counts GPIO IRQ events; it is not an accurate high-frequency logic
analyzer. It suits the prepared slow four-output test and can miss fast edges.

## Files

- `pico/main.c`, `pico/CMakeLists.txt`: RAM observer sources.
- `pico/mrv308_pin_observer.elf`, `.uf2`: verified local RAM artifacts.
- `capture_pico.py`: acquisition through pyserial.
- `pico_baseline.log`: actual four-input measurements.
- `fpga/`: generator source, pin-map template, scripts and synthesis log. Not loaded into FPGA.
- `backup/pico_original_flash.bin`: verified original Pico dump, SHA-256 `a79e99ef78d57cd579c4fb0af7df978ea665122a799a6cf733878bd08ecd6b35`.

MRV308 Flash, eFuse and Pico Flash were not written in this test.
