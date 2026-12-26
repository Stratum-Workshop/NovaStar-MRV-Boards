# MRV308 programming and recovery

The **Programming** section covers firmware installation, volatile configuration
loading and board recovery.

| Method | Status |
|---|---|
| Pico + clean direct JTAG -> FPGA SRAM | Verified with image `0x6B218499`; primary Rebuild path |
| USB-Blaster + OpenOCD -> FPGA SRAM | Verified for the blank probe and the separate DHCP/UDP image |
| Former vendor burst path | Not accepted: completed with DONE=0 |
| Persistent installation of new MCU/FPGA firmware in Flash | Not accepted; a complete installer is not ready |

Before loading, verify the [pinout](../Pinout/Readme.md), halt the GD32 and use direct
JTAG wiring. The service Pico and clients are described in
[Pico_Programmer](../Pico_Programmer/Readme.md). Historical COM port names are not
permanent device identifiers.

## Prepare a validated direct SVF

These commands run **offline**, without contacting a board. From the repository root:

```powershell
$rebuild = Resolve-Path MRV_Version/MRV308/Tests/MRV308_Rebuild
$build = Join-Path $rebuild 'fixtures/20261215_181905_cpu_hostname_final_1215'
$out = Join-Path $rebuild 'build/out/direct_next_run'
pwsh -File "$rebuild/host/prepare_direct_svf.ps1" `
  -BuildDir $build -OutDir $out -Python python
```

Install `Apps/HQFPGA/build/hqdnload/cable.exe` locally, or pass `-Cable`.
The output directory must be new. The converter and validator check SRAM rows,
EBR addresses/words and the permitted command sequence. Preparation itself does
not load the FPGA.

For hardware loading, qualify JTAG and halt the MCU first. Use `jtag_host.py direct`
with explicit `--record`, `--svf`, `--khz` and `--result` arguments. Operating
conditions and completed runs are documented in the
[loader report](../Tests/MRV308_Rebuild/docs/10_FPGA_Fixes_EN_2026-12-15.md) and
[CPU/EBR report](../Tests/MRV308_Rebuild/docs/11_CPU_EBR_Diagnostics_EN_2026-12-15.md).
Use the validated direct workflow rather than the historical burst path.

Acceptance requires **full STATUS `0x002341A0`**, comparison of every row, and
functional CPU/hostname/MAC checks. DONE=1 alone does not qualify EBR/CPU operation.
The saved bench runner `evidence/fpga_research_2026-12-14/run_experiment.ps1` uses
the GP14 relay and restores the factory configuration in `finally`; allow this
cleanup to finish. `-PreparePhy` applies the volatile TX=0109/RX=0011 PHY mode
required by the final image.

## USB-Blaster / OpenOCD

[SVF_OpenOCD_Test](SVF_OpenOCD_Test/README.md) contains the DLL bridge source,
configuration, minimal RTL, successful SVF and full-comparison log. Local OpenOCD/DLL
binaries are excluded from Git; exact versions and SHA-256 values are recorded in
`SVF_OpenOCD_Test/runtime_manifest.json`. Testing used an isolated OpenOCD package
with a bridge to the installed Altera driver. The Altera DLL path in the bridge
source belongs to the tested PC and must be adjusted when rebuilding elsewhere.

By default, `run.ps1` **loads the blank probe**; it is not a read-only status check.
The DHCP design uses its own `mrv308_ip_sram_verified_sequence.svf`.
Success requires `SRAM_FULL_READBACK_AND_DONE_PASSED` with zero comparison errors.

## Backups and factory recovery

Original dumps were moved without content changes to the local
`Programming/Backups/original` directory, which Git ignores. Original manifests
remain under `Tests/Investigation_2026-12-02/backup_manifest*.json`. Paths in those
manifests record provenance and are not current programming commands.

After an SRAM experiment, release debug/SPI/JTAG and fully power-cycle MRV308.
Factory firmware then loads the configuration from unchanged Flash. This restores
operation after volatile loading; it does not repair arbitrarily overwritten Flash.
Keep verified recovery dumps separately from the Git repository.
