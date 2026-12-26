# Verified Pico SWD setup for MRV308

GP10 -> U5.21/PA13/SWDIO; GP11 -> U5.22/PA14/SWCLK; common GND.
The existing GP6 -> J6(4)/NRST connection is low/Hi-Z only. ST-Link was disconnected.

RAM image: `mrv308_swd_probe.elf`, also present under `../pico/`. The source is
`../pico/swd_probe.c`; build target `mrv308_swd_probe` in the shared `../pico/`
CMake project, always with PICO_NO_FLASH=1.

Historical tested-PC commands for loading without writing Pico Flash:

```powershell
& 'C:/Users/globi/.pico-sdk/picotool/2.3.0/picotool/picotool.exe' reboot -u -f
Start-Sleep -Seconds 2
& 'C:/Users/globi/.pico-sdk/picotool/2.3.0/picotool/picotool.exe' load -v -x './mrv308_swd_probe.elf'
```

The RAM image uses USB serial EEEEEEEEEEEEEEEE. On the tested PC, pyserial was
available in E:/Thonny/python.exe. Commands end with LF:

- `?`: identification.
- `s`: passive GP10/11 readings with three weak-pull settings, then Hi-Z.
- `p 10 11 1000 1 0 1 0 1`: GP10 DIO, GP11 CLK, nominal 1000 kHz, JTAG-to-SWD E79E, no reset, turnaround 1, normal phase, SWDIO pull-up. Returns three DPIDR values with parity.
- `i`: power debug/AP and read CTRL/STAT and AP ID. Returns two JSON lines.
- `m 08000000 256`: read 256 words at 0x08000000.
- `x`: release GP10/11/NRST as inputs.

Probe arguments: DIO CLK kHz method reset turnaround phase pull.
Methods 0=line reset and 1=E79E were verified; 2=dormant and legacy 3=EDB6 are
implemented but were unnecessary. Reset modes: 0=none, 1=hold while reading,
2=pulse before SWD selection, 3=select under reset then release before reading.
Every held-reset operation ends by releasing reset.

`sweep_pico_swd.py --out NEW_DIR` searches for a valid ID and reads 64 KiB twice
when Flash is accessible, stopping the search after a valid ID. `pico_swd_details.py`
contains the performed reversed-wiring checks and register snapshots.
`mcu_steady_state.py` records normal-boot configuration without reset;
`analyze_mcu_pico.py` compares the dumps and application.

MCU address-space writes are not implemented. Service writes only configure
SW-DP/AHB-AP registers for reading. Flash, option bytes and MCU SRAM were unchanged;
the core was not halted. Scripts finish with `x`. Removing Pico power returns it
to the saved SpectraPico Flash firmware; reload the RAM probe before reuse.
