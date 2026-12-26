# MRV308_Rebuild — boot sequence, Flash partitions and recovery (DEL-01 plan)

Status: **plan. Nothing in this document has been executed.** It must be reviewed, and every "Verify before use" step passed, before any persistent programming (ARC-05). No MCU, FPGA, Pico or external Flash content has been written in the session that produced it.

## 1. What exists today (from the 2026-12-02/03 investigation)

| Item | Location | Evidence |
|---|---|---|
| GD32 internal Flash, full 64 KiB, two equal reads | `Investigation_2026-12-02/dumps/mcu_pico_swd/` | `SWD_PICO_REPORT_RU.md` |
| GD32 option bytes (SPC=A5, no read protection) | same | same |
| External GD25Q32 4 MiB, two equal reads, SHA-256 `01bf5f9a…87c0` | `dumps/external_spi/` | `analysis/external_flash/summary.json` |
| FPGA SRAM restore SVF, verified | `dumps/fpga_original_sram_restore_VERIFIED.svf` | `REPORT_RU.md` |
| Pico original Flash | full backup archive | `README_BACKUPS_RU.md` |
| Combined archive | `MRV308_full_backups_with_MCU_PicoSWD_20261202.zip` | `SHA256SUMS.txt` |

### 1.1 Factory boot chain as reconstructed

1. **GD32 resident bootloader** 0x08000000–0x08000BFF validates two copies of the application package. The internal copy has its header at 0x08000C00, vectors at 0x08000D00, markers 0x0F1E2D3C at 0x0800F800 and 0x4B5A6978 at 0x0800FFFC, and checksum at 0x0800F804. The external copy has its header at 0x101000, marker/checksum at 0x100000 and marker at 0x10FFFC. Checksum = `(0x5555 + Σ bytes of 256-byte header + payload) & 0xFFFF`.
2. With **SWRSTF clear**: if both copies are valid it jumps to the internal copy; if one is invalid it repairs it from the other; if both are invalid it loops through software reset.
3. With **SWRSTF set (software reset)**: if the external copy is valid it is **copied over the internal copy**.
4. **Factory application** V1.1.3.0 configures the FPGA in Passive Serial (PB4 DCLK, PF0 DATA0, PF1 nCONFIG) from an image in external Flash (0x001000 V4.5.2.1 or 0x081000 V4.5.2.0; which one it selects is not established).

### 1.2 Consequences for the new product

* **Trap 1 — software reset restores the factory application.** Any `NVIC_SystemReset()` in new firmware, or a debugger SYSRESETREQ, replaces the new application with the external factory copy. The new firmware must never use a software reset while the external slot holds the factory package; it uses the watchdog (FWDGT) for intentional resets. This behaviour is also the planned rollback mechanism (§5).
* **Trap 2 — "empty" Flash is not free.** The factory application contains the literal addresses **0x26A000, 0x26A200, 0x26A800, 0x26B000** and **0x2AFFFF**, inside 0x200000–0x3FFFFF, which read as all-FF. It probably writes there at run time (logs, settings or an update staging area). Any rollback to the factory application can therefore erase or write 0x200000–0x2FFFFF. New partitions avoid that range.
* **Trap 3 — the factory application may write 0x121000–0x12F000 and 0x139000–0x139500** (literal addresses; non-FF data today). These stay untouched and are not used by the new product.

## 2. External Flash partition map (proposal)

All boundaries are 64 KiB-block aligned, so a block erase can never cross a partition.

| Range | Size | Owner | Content | Rule |
|---|---:|---|---|---|
| 0x000000–0x0FFFFF | 1 MiB | factory | FPGA V4.5.2.1 at 0x1000, V4.5.2.0 at 0x81000 | **never written** |
| 0x100000–0x10FFFF | 64 KiB | factory bootloader | external MCU package slot | written only by the rollback procedure, never by new firmware |
| 0x110000–0x1FFFFF | 960 KiB | factory | factory data (0x121000…, 0x130000–0x1FFFFF non-FF) | **never written** |
| 0x200000–0x2FFFFF | 1 MiB | factory app (suspected) | referenced at 0x26A000–0x2AFFFF | **never written** by new firmware; kept free for factory rollback |
| 0x300000–0x300FFF | 4 KiB | Rebuild | manifest copy A | |
| 0x301000–0x301FFF | 4 KiB | Rebuild | manifest copy B | |
| 0x302000–0x303FFF | 8 KiB | Rebuild | configuration ping-pong (2 × 4 KiB) | MAC, static-IP fallback, NTP server, timezone, polling period |
| 0x304000–0x305FFF | 8 KiB | Rebuild | calibration ping-pong (2 × 4 KiB) | PA2 divider, VREFINT, temperature points; written only by the service-console `cal save` command (`fw/calib.c`, `cal_t` in `fw/store.h`) |
| 0x306000–0x30FFFF | 40 KiB | Rebuild | web assets (gzip) | `index.html.gz` + small JSON schema |
| 0x310000–0x34FFFF | 256 KiB | Rebuild | FPGA slot 0 | 256-byte "MRS1" slot header, then the HqFPGA `.bit` unchanged (~182 KiB; the factory slots hold their `.bit` in the same form) |
| 0x350000–0x38FFFF | 256 KiB | Rebuild | FPGA slot 1 | same |
| 0x390000–0x3EFFFF | 384 KiB | Rebuild | test journal ring (96 sectors × 4 KiB) | §6 |
| 0x3F0000–0x3FFFFF | 64 KiB | Rebuild | GD32 application package backup (new) | used only by the recovery tool, not by the factory bootloader |

**Verify before use (ARC-05):**

1. Run the factory firmware for ≥ 1 h with normal display traffic, then dump 0x200000–0x3FFFFF twice. Any non-FF byte in 0x300000–0x3FFFFF stops the plan; the map is then redrawn.
2. Disassemble the factory application paths that compute SPI Flash addresses (`MCU_annotated_disassembly.txt`, literals above). Confirm that no computed address reaches ≥ 0x300000, or bound the highest one.
3. Read the GD25Q32 status registers 1–3 (BP/SEC/CMP and SRP bits) and record them. Do not change the factory protection bits. If the upper 1 MiB is protected, stop and decide.
4. Record PB3 (/WP) behaviour in the factory firmware.

## 3. Manifest (two copies, highest valid sequence wins)

```c
struct rebuild_manifest {          /* little-endian, 256 bytes, CRC-32C over bytes 0..251 */
    uint32_t magic;                /* 'MRB1' = 0x3142524D */
    uint32_t sequence;             /* incremented on every manifest write */
    uint32_t layout_version;       /* 1 */
    struct slot {
        uint32_t offset;           /* 0x310100 or 0x350100: the .bit, past the slot header */
        uint32_t length;           /* bitstream bytes */
        uint32_t crc32c;           /* of bitstream */
        uint8_t  sha256[32];       /* of bitstream, for host-side audit */
        uint32_t build_id;         /* same value is readable from FPGA register BUILD_ID */
        uint16_t phy_tx_delay;     /* D08:11 value validated for THIS build (NET-03) */
        uint16_t phy_rx_delay;     /* D08:15 value validated for THIS build */
        uint8_t  state;            /* 0 empty, 1 written, 2 trial, 3 confirmed, 4 failed */
        uint8_t  boot_attempts;
        uint8_t  reserved[2];
    } slot[2];                     /* 56 bytes each */
    uint8_t  active;               /* slot to try first */
    uint8_t  reserved[127];        /* 12 + 112 + 1 + 127 = 252 */
    uint32_t crc32c;               /* offset 252 */
};
```

This is the **Flash** layout; it is unchanged. Since 2026-12-04, the C structs in `fw/store.h` (`manifest_t`, `config_t`, `cal_t`) stop at their last field: 125, 36 and 96 bytes. They no longer carry the reserved and CRC fields, because three 256-byte copies did not fit the GD32's SRAM budget (2026-12-04 audit). `fw/store.c` builds each 256-byte record in the shared `store_page` buffer (struct, zeros up to byte 251, CRC-32C at 252: `STORE_REC_LEN` / `STORE_CRC_OFF`). It checks a record with a streamed CRC over 32-byte pieces. `host/make_fpga_slot.py` and the golden vectors in `fw/test/test_store.c` use exactly these bytes.

The PHY delay pair is stored per FPGA build because NET-03 requires timing to be revalidated for every implementation; the GD32 applies it after the last PHY reset.

**Building the images: `host/make_fpga_slot.py`.**

* **Slot image.** It takes the `.bit` and `build_record.json` from `build/run_build.ps1`, which now records the `.bit` SHA-256, and writes:
  * a 256-byte slot header (packed little-endian, layout below);
  * then the `.bit`.

  | Offset | Field |
  |---|---|
  | 0 | magic `MRS1` |
  | 4 | layout version |
  | 6 | slot |
  | 7 | kind: 0 release, 1 R-4 test image, 2 diagnostic (timing not accepted) |
  | 8 | bitstream length |
  | 12 | bitstream CRC-32C |
  | 16 | SHA-256 |
  | 48 | BUILD_ID |
  | 52 | PHY delays tx/rx |
  | 56 | design name (24) |
  | 80 | build time (24) |
  | 104 | LE (u16) |
  | 106 | EBR |
  | 107 | PLL |
  | 108 | timing flags: bit 0 accepted, bit 1 internal met, bit 2 RGMII I/O constrained |
  | 110 | worst setup WNS ps (i32) |
  | 114 | worst hold WNS ps (i32) |
  | 252 | CRC-32C of bytes 0–251 |

  Headers made before 2026-12-05 have zeros from 104.

  **Timing gate** (2026-12-05 audit 07, finding 3): a release slot needs the record's `timing_accepted`. `--diagnostic` builds a slot from a build that fails it, with kind 2.

  The boot itself needs only the manifest. After a successful boot the GD32 reads the header of the slot it booted (`fw/store.c` `slot_info_read()`) and checks it against the manifest's length and CRC. `/api/id` then reports:
  * `fpga.le`/`ebr`/`pll` from the header, because the FPGA's own static words are built as 0;
  * `fpga.img` (`rel`, `diag` or `test`).
* **First install.** Slot 0 *trial*, slot 1 empty, `active` 0, and both manifest copies at sequence 1.
* **Update.** It reads the current pair (a read of 0x300000–0x301FFF) and picks the newest valid copy as `fw/store.c` does. It simulates `boot_fpga()` to find the slot the board actually boots, and writes the new image to the *other* slot as *trial*. It refuses when that would overwrite the only confirmed image. It then produces one manifest page, sequence + 1, for the copy the firmware itself would overwrite.
* **Plan.** It writes `install_plan.json` with the `flash_writer.py write-ext` commands in a safe order: slot first, manifest last. Each of those runs needs its own approval token.
* **Read-backs.** `--inspect` and `--inspect-slot` decode read-backs.
* **R-4 test image.** `--test-image` builds a deliberately non-booting image: any `.bit` with a BUILD_ID the FPGA will not report.

## 4. Production boot sequence (GD32 application)

| Step | Action | On failure |
|---|---|---|
| 1 | Factory bootloader validates the package and jumps (unchanged) | factory loop |
| 2 | Clock tree to the configured frequency; FWDGT enabled (4 s); record the reset cause from RCU_RSTSCK, then clear it | — |
| 3 | Pulse PHYRSTB (PB5) low 20 ms, then release and wait 150 ms. **The PHYs must run before the FPGA is configured**: E1, the FPGA PLL reference, is U6's 25 MHz CLKOUT. Step 8 therefore no longer releases the reset; it only configures the PHY. (Corrected while writing `fw/main.c`; an earlier draft held the PHYs in reset during FPGA load.) | — |
| 4 | Read both manifest copies; choose the highest valid sequence | no manifest → step 11 |
| 5 | Select slot = `active` if its state is confirmed or trial with `boot_attempts < 3`; else the other slot only if it is confirmed (never a second trial) | none → step 11 |
| 6 | Increment `boot_attempts` (trial slot only, one manifest write) | |
| 7 | Stream the bitstream from external Flash over SPI0 into Passive Serial: nCONFIG pulse, wait nSTATUS (not wired — use a timed wait as the factory code does; to confirm from disassembly), clock DATA0 on DCLK. Then verify CRC-32C of what was read and check that the FPGA answers `BUILD_ID` over SPI with the manifest value | mark failed, retry other slot |
| 8 | Read PHY ID (expect 0x001CC916 at MDIO 2), check CLKOUT (A43:19 & 0x801 = 1), write D08:11/D08:15 from the manifest and read back. Read link/speed/duplex from A43:1A (MDIO sequences ported from the verified Pico bridge code) | PHY fault telemetry; continue (web stays unreachable, journal records it) |
| 9 | Write MAC, hostname, static fallback and polling parameters into FPGA registers, then release FPGA network reset | |
| 10 | Trial slot: after DHCP bound (or, with `NET_STATIC_ONLY` configured, its static address; a static *fallback* does not count) + one HTTP 2xx response sent completely (`http_ok_count()`; received TCP traffic does not count) + 10 min uptime, set state = confirmed, attempts = 0. A failed manifest write is undone in RAM and retried every 60 s | watchdog reset → step 5 tries the other slot |
| 11 | No valid Rebuild image: stay in a minimal mode (USART0 service console only). **Do not** fall back to a factory FPGA image automatically, because the factory FPGA expects the factory MCU protocol. | user runs rollback (§5) |

Cold boot with Pico and PC absent is covered by steps 1–10. Nothing requires SWD or a halted MCU (ARC-03).

## 5. Installation and rollback procedures

Preconditions for **any** persistent write:

* **R0.** A Pico SWD *Flash writer* exists and has been tested on the GD32 by writing and verifying a scratch page in an area the factory bootloader does not check. The current probe is read-only, and the 64 KiB internal dump cannot be restored without a writer. The writer is written (§5.4) but not compiled or run; R0 is met only once `flash_writer.py r0-test` passes on the board.
* **R1.** The full backup archive SHA-256 values have been rechecked on the lab machine.
* **R2.** A USB-Blaster SRAM load of the new FPGA image has passed all DEL-03 tests (volatile, as was done for the DHCP image).
* **R3.** The user explicitly approves each persistent write step.

### 5.1 Install

1. Write the Rebuild FPGA bitstream to slot 0 (0x310000) and the manifest copies. Read back and verify CRC. Factory areas are untouched.
2. Write the web assets and the initial configuration (MAC derived from the GD32 UID, §7).
3. Build the GD32 application as a **factory-format package**: 256-byte header with length, payload linked at 0x08000D00, markers at 0x0800F800/0x0800FFFC, checksum at 0x0800F804. The checksum algorithm is the reconstructed one; a host tool computes it and checks it against the factory package (0xD727) as a self-test.
4. Program the internal package region 0x08000C00–0x0800FFFF through SWD. Do **not** touch 0x08000000–0x08000BFF (bootloader), the option bytes, or the external slot 0x100000.
5. Power-cycle. The bootloader sees two valid copies (new internal, factory external) and jumps to the new one without copying.

### 5.2 Rollback to factory

* **Software path:** issue a software reset (SWD AIRCR SYSRESETREQ, or the service-console command `factory-rollback`). The bootloader copies the factory package from 0x101000 to internal Flash; the factory application then boots the factory FPGA image from 0x001000/0x081000. *Inferred from disassembly, not yet executed* — test it once with R0 in place before relying on it.
* **SWD path:** `flash_writer.py restore-mcu --backup dumps/mcu_pico_swd/GD32F330G8U6_internal_flash_08000000_64KiB_read1.bin` writes the dump's package region 0x08000C00–0x0800FFFF back and verifies it (§5.4). The bootloader pages were never erased, so they need no restore.
* **FPGA without MCU:** load `dumps/fpga_original_sram_restore_VERIFIED.svf` via USB-Blaster, as already verified.
* **External Flash:** only 0x300000–0x3FFFFF is ever written by the new product. To return it to its original state, erase those 16 blocks; the original was all-FF.

### 5.3 Rollback of a bad Rebuild image

Watchdog resets during the trial state increment `boot_attempts`. At 3 the other confirmed slot is used. A new FPGA image is always written to the non-active slot.

### 5.4 The Pico Flash writer (R0)

`pico_writer/writer.c` is a RAM-only Pico program; the Pico's own Flash is not touched. `host/flash_writer.py` drives it. Both are written offline and have not been compiled or run.

**Wiring.** It uses only the wiring that has already worked on this board:
* SWD on GP10/GP11, as used for the verified 64 KiB dump.
* NRST on GP6, open drain.
* SPI on GP1/GP3/GP5/GP7: SCK, MOSI, Flash /CS (PA15) and MISO, as used by the verified read-only `flash_reader`.

**External Flash (target `x`):**
* **Bus ownership.** The GD32 is held in reset for the whole session, so its SPI pins are inputs.
* **Bus check.** Before driving anything, the Pico checks that SCK, MOSI, MISO and /CS follow both its pull-up and its pull-down, which shows no other device drives them. If one is driven, typically by a configured FPGA, the session refuses to start. The remedy is `flash_writer.py hold-reset` followed by a power cycle of the board: with the GD32 held in reset from power-on, the FPGA is never configured. Whether a blank SL2 has weak pull-ups strong enough to fail this check is unknown (VERIFY). If it does, use a USB-Blaster blank load as for the original dumps.
* **Identity and protection.** JEDEC must read `c84016` three times. SR1 block-protect bits, SRP0, SRP1 and CMP must all be 0; the writer never changes them.
* **Commands.** The only opcodes are 9F 05 35 03 06 04 20 02. 4 KiB sector erase and page program are allowed only in 0x300000–0x3FFFFF.

**GD32 internal Flash (target `m`):**
* **Halting the core.** NRST is held, SWD attaches (DPIDR `0x2BA01477`), and DEMCR.VC_CORERESET plus a halt request are set. NRST is then released, so the core stops at its reset vector before any bootloader instruction. The watchdogs are frozen in DBG_CTL0.
* **Identity.** FMC_PID must be `0x47384733` and OBSTAT must show PLEVEL 0.
* **Allowed writes.** Page erase and word program only in 0x08000C00–0x0800FFFF, through an allow-list:
  * FMC_KEY: the two unlock keys only.
  * FMC_STAT: clearing flags only.
  * FMC_CTL: PG, PER, PER|START, LK or 0 only.
  * FMC_ADDR: inside the armed window.
  * DHCSR, DEMCR and DBG_CTL0: fixed values.
* **Never written.** FMC_OBKEY, the option bytes, the bootloader pages and AIRCR. A software reset therefore cannot happen.
* **Ending a session.** The vector catch is cleared while NRST is held, and NRST is then released. That is a pin reset, so the bootloader takes its normal path.
* **Verify.** The FMC register layout and key values must be checked against the GD32F3x0 User Manual. The R0 test exercises all of them on a scratch page.

**One operation per approval:**
* The host prints a plan: target, window, image SHA-256 and CRC-32, the areas that stay untouched, and the UTC date.
* It also prints an approval token, which is a hash of that plan. Nothing is written unless the same command is re-run with `--approve <token>`. A token fits only that plan and expires at the end of the day.
* The Pico is armed with the window and its final CRC. Erase and program outside the armed window are refused and counted. An arm lasts at most 600 s.
* Only units that change are erased. Every erase is checked blank, every program is read back, and the Pico refuses to program bytes that are not erased.
* `F` recomputes the window CRC on the Pico. The host then reads the whole window back independently and compares it byte for byte.
* The pre-image, post-image, plan, token and a full log are kept under `evidence/flash_writer/`.

**Safety net for the MCU package.** If power fails during `write-mcu`, the internal package is invalid and the factory bootloader restores the factory package from external 0x101000. That copy is never written.

**R0 test.** `flash_writer.py r0-test`:
* Requires both scratch windows to be blank, as they are in the backups.
* GD32 page 0x0800F400–0x0800F7FF: after the 24 452-byte factory application and before the marker page, so it is outside the bootloader's checksum and markers.
* External sector 0x3FF000–0x3FFFFF.
* Writes a pattern to each, verifies it, erases it again and verifies the blank state, which leaves both exactly as they were.

**Typical use after R0:**
* FPGA images, manifest, configuration and web assets: `write-ext --image … --addr 0x310000`, and so on.
* MCU application: `write-mcu --package build/mrv308_rebuild_mcu.bin --backup <verified dump>`.
* MCU factory rollback: `restore-mcu --backup <verified dump>`. It writes only 0x08000C00–0x0800FFFF of the dump, whose SHA-256 must be `6850a826…3c33`.
* External rollback: `erase-ext --addr 0x300000 --len 0x100000`.

## 6. Test journal storage (LOG-01..03)

* Two rings, so detail can never evict summaries:
  * **Summary ring** 0x390000–0x3D7FFF: 72 sectors × 16 records of 256 B = 1152 slots, oldest overwritten first. A ring of S sectors holds between (S−2)×16 and (S−1)×16−1 records: the sector after the head is always erased, and the head sector refills. That makes **1120–1135 records** here; each power-up adds one BOOT record among them. So LOG-02 (≥ 1000 job summaries) holds unless more than 120 power-ups fall within the last 1000 jobs.

    Corrected while writing `fw/test/test_journal.c`. The earlier 64-sector ring was described as keeping 1008 summaries, but it drops to 992 records right after an erase-ahead.
  * **Detail ring** 0x3D8000–0x3EFFFF: 24 sectors = 384 slots, ≥ 352 records retained, holding CHECKPOINT records only. A 30 s throughput job writes 4: one at start, then one per 10 s. Detail is therefore retained for at least the newest **88 such jobs**, and for more short ones. A summary whose detail has been overwritten says so: `/api/journal/ivl` reports `complete:false`.
* Record types:
  * `JOB_SUMMARY` (summary ring): one per job.
  * `BOOT` (summary ring): boot ID, build IDs, reset cause.
  * `CHECKPOINT` (detail ring): written when a job starts running, then every 10 s. For throughput jobs it is written after every 10 one-second samples, and once more at the end if samples remain. Each holds the totals so far plus the samples since the previous checkpoint. The checkpoints are also the job's interval detail, so a job's length is no longer limited by a fixed sample buffer.
  * `JOB_INTERVALS` (type 2) is no longer written.
* Header: magic, type, 32-bit global sequence, boot ID, payload length, CRC-32C. A record is valid only if its CRC is good; a torn page program yields an invalid CRC and the record is skipped.
* Boot scan: read the first record of each sector to find the sector with the highest sequence, then scan within it. At most 96 + 16 reads.
* At least one fully erased sector always lies ahead of the head. A sector is erased (≈ 45 ms typical, 400 ms max on GD25Q32 — check the data sheet) when the head enters the previous sector, never in the job-completion path.
* The actual retention limits and overwrite policy are reported by `/api/journal/info` and shown in the UI (LOG-02).
* Maximum tail loss: a job running at power loss loses at most the 10 s since its last checkpoint, and it is never lost entirely, because a checkpoint is written when it starts. At the next boot, before the new `BOOT` record, `jrec_recover_interrupted()` in `fw/jrec.c` (called from `fw/jobs.c`; host-tested by `fw/test/test_recovery.c`) compares the two newest records:
  * the newest detail record is a CHECKPOINT of boot B;
  * the newest summary-ring record is B's `BOOT` record, or the summary of an earlier job of B (job IDs grow within a boot).

  If both hold, the checkpointed job has no summary. Its summary is rebuilt from the last checkpoint with result `interrupted`, reason −2, end time = that checkpoint, and after-counters / local address / link unknown (`null`). It is filed under boot B, with `det_seq` pointing at its first checkpoint. Completed summaries are written before the job is reported "complete" in the UI.
* Wear (typical endurance 100 000 cycles; confirm against the GD25Q32 data sheet):
  * Summary ring, 1000 jobs/day: about 1 erase per sector per day.
  * Detail ring, 1000 short jobs/day: about 4 per sector per day.
  * Detail ring, tests running back-to-back 24 h a day (one checkpoint per 10 s): about 17 per sector per day, about 16 years.
  * A checkpoint can coincide with the ring's erase-ahead: one sector erase (45 ms typical, 400 ms maximum) in the main loop during a running test. The fast path does not depend on the GD32, so the test traffic is not affected; HTTP answers pause for that time.
* Never written per packet. Never erases configuration, calibration or factory areas: the erase routine refuses any address outside 0x390000–0x3EFFFF.

## 7. MAC address (NET-02)

`MAC = 0x02 : CRC-32C(UID96 ‖ "MRV308") : first byte of CRC-32C of the same input with byte 0 xor 0x5A`, i.e. 40 bits derived from the 96-bit UID (UID read at 0x1FFFF7AC on this board). It has the locally-administered bit set and the multicast bit clear. As implemented in `fw/store.c`, this uses the CRC-32C code the firmware already needs, instead of the SHA-256 of an earlier draft; collisions between two boards remain very unlikely, but this is still not an allocation. The boot ID used by DHCP XIDs and the journal is the journal's next sequence number, so no configuration write is needed on every boot. It is computed once at first boot, stored in the configuration partition, and read from there afterwards, so it survives reboots and firmware updates. It is unique per board with very high probability, but it is **not** an IEEE-assigned address. If a vendor OUI allocation is required, the configuration field accepts an explicit MAC instead.

For this board, UID `32375B0D 01183338 36303736` gives **`02:98:a6:2a:45:df`**. This was computed with the algorithm of `host/rebuild_bridge.py` and is checked against `fw/store.c` by `fw/test/test_store.c` (S3), so the volatile bring-up and the installed firmware use the same address.

## 8. Open items blocking persistent programming

| # | Item | Needed for |
|---|---|---|
| 1 | Pico SWD Flash writer: written (§5.4), not compiled; R0 test on the board pending | all of §5 |
| 2 | Upper-range Flash verification (§2 steps 1–4) | partition map |
| 3 | Passive Serial timing and nSTATUS/CONF_DONE handling from the factory loader disassembly | boot step 7 |
| 4 | One supervised test of the software-reset rollback path | §5.2 |
| 5 | GD25Q32 erase/program timing from its data sheet (not in `Documents/`) | journal timing |
