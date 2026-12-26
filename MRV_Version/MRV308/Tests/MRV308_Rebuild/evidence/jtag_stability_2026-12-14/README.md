# JTAG stability evidence — 2026-12-14

Outcome: [Russian report](../../docs/09_JTAG_Stability_RU_2026-12-14.md).

- `summary.json`, `summarize.py`: strict totals, verified against all four raw readbacks.
- `baseline_running.json`, `baseline_halted_2.json`: original wiring, running/halted MCU.
- `direct_running.json`: wiring without adapters, running MCU; residual errors remain.
- `direct_halted_readback_1.*`: direct wiring, halted MCU, first exact factory readback.
- `installed_cycle_1.*` .. `installed_cycle_3.*`: installed rebuild-6.2, three GP14 cycles,
  register stress, long BYPASS (including Pause-DR), three more exact factory readbacks.
- Each `.jsonl` retains every command and response; no retry-to-pass is used.
- `final_state.json`: Flash bridge identity, GP14 ON, MCU released, NRST high, JTAG released.
- `running_guard.*`: CLI refuses readback while MCU is running, before sending JTAG commands.
- `pico_flash_before.bin`: complete 2 MiB backup of SpectraPico before replacement.
- `flash_install.log`: Pico Flash write/verify. No target MCU/external Flash write occurred.
- `artifacts.json`: delivered firmware sizes/hashes. `previous_*_artifacts/` retain prior images.
- `*_configure.log`, `*_build.log`, `final_flash_rebuild.log`: Pico SDK builds.

`baseline_halted.json` records an early host-runner response-framing error (the halt
command emits multiple JSON replies); the runner was corrected to await the final kind.
The subsequent `baseline_halted_2.json` completed successfully.

`halted_readback_1.jsonl` is an interrupted run stopped for user rewiring; it is not
a completed readback or a restore image and is excluded from qualification totals.
Old audit_2026-12-14 raw dumps remain unverified; this new work does not rehabilitate them.

Qualification applies to direct wiring with the GD32 halted. Burst/EBR loading and the
new network stack are still separate acceptance work.
