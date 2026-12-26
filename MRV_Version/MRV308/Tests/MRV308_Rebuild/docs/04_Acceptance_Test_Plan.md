# MRV308_Rebuild — acceptance test plan

Status: **plan, not executed.** Every test runs on real hardware. Section 10 of the requirements states that no feature is accepted solely from simulation, a synthesis percentage or a screenshot. Each test therefore names the raw evidence file it must produce. Host scripts referenced here are in `host/`.

## 0. Test bench record (TEST-08) — fill once per session

| Item | Value |
|---|---|
| PC OS build, NIC model, driver, link speed | |
| PC MTU (`netsh interface ipv4 show subinterfaces`) | |
| VPN state and exception for the board's actual IP | |
| Route to board (`route print`, `Find-NetRoute -RemoteIPAddress <ip>`) | |
| iperf3 client version (`iperf3 --version`), pinned binary SHA-256 | |
| Switch/router models between PC and board, their link speeds | |
| Board FPGA build ID, GD32 build ID, manifest slot | |
| Board IP **as leased now** (not 192.168.1.60 by assumption) | |

`host/iperf_matrix.ps1` collects the PC half automatically into `evidence/<date>_iperf/bench.json` and refuses to run if the route to the board goes through a VPN adapter. Scripts named below that are not yet in `host/` are listed as open items in `README.md`.

## 1. Build, resources, timing

| ID | Req | Procedure | Pass | Evidence |
|---|---|---|---|---|
| B-1 | OPT-03 | Build ablation rows A0–A11 (architecture §8.2) with identical tool/version/SDC | all rows built and reported | `build/ablation.csv`, logs |
| B-2 | OPT-05 | Post-route report of the selected build | LE ≤ 12032, setup and hold WNS ≥ 0 **with** RGMII I/O and CDC constraints active | `build/release_timing.rpt` |
| B-3 | OPT-04 | Netlist search for capture/test-generator modules in the release build | none present | `build/release_hierarchy.txt` |
| B-4 | MON-02 | Read `STATIC_LE/EBR/PLL` over SPI | equals B-2 report | `evidence/regs_static.json` |

## 2. Boot, recovery, identity

| ID | Req | Procedure | Pass | Evidence |
|---|---|---|---|---|
| R-1 | ARC-05 | Re-verify backup archive SHA-256 values; then `host/flash_writer.py r0-test --part both`: pattern written to the scratch windows GD32 0x0800F400 and external 0x3FF000, verified, erased, verified blank; Pico `?` reports 0 refused writes | all hashes match; both parts `ok`; post-test read of both windows all 0xFF; board boots the factory firmware afterwards (UART banner, factory FPGA status) | `evidence/backup_verify.txt`, `evidence/flash_writer/<UTC>_r0/` |
| R-2 | ARC-05 | Upper Flash verification (boot plan §2 steps 1–4) | 0x300000–0x3FFFFF all-FF after 1 h factory run; status regs recorded | `evidence/flash_upper_{a,b}.bin`, `flash_status.json` |
| R-3 | ARC-03 | Cold boot ×10 with Pico unplugged and PC absent, then connect the PC to the LAN only | web UI reachable ≤ 15 s after link up, each time | `evidence/coldboot.csv` (time to DHCP bound, to first HTTP 200) |
| R-4 | ARC-05 | Trial-slot rollback. With a confirmed slot running:<br>1. Build a deliberately non-booting image: `make_fpga_slot.py --test-image --build-id 0xDEADBEEF --bit <factory payload> --current <manifest read>`.<br>2. Write it with its plan.<br>3. Power-cycle.<br>4. Remove power during the 10 min trial window three times on a good trial image (boot-attempt counting). | The non-answering image is marked `failed` on its first boot, and the board runs the confirmed slot in the same boot (UART `boot: FPGA did not answer…`). The good trial interrupted three times is abandoned at the third attempt. `--inspect` of a manifest read shows both outcomes | `evidence/slot_rollback.log` + manifest read-backs |
| R-5 | ARC-05 | Factory rollback (§5.2 software path), once, supervised | factory MCU + FPGA run; UART 55 AA packets resume | `evidence/factory_rollback.log` |
| R-6 | NET-02 | MAC over 5 reboots and one firmware reinstall | identical; LA bit set; derived from UID as documented | `evidence/mac.json` |

## 3. Network identity and robustness

| ID | Req | Procedure | Pass | Evidence |
|---|---|---|---|---|
| N-1 | NET-06 | Delete any old router entry for the MAC; cold boot; read the router's **fresh** client list | entry for board MAC/IP shows name `MRV308_Rebuild` | router export/screenshot **plus** PC capture of DISCOVER/REQUEST showing option 12 = `MRV308_Rebuild` (`host/dhcp_sniff.py`) |
| N-2 | NET-01 | Configure the router lease to 2–5 min (or use a test DHCP server); observe ≥ 3 renewals | unicast REQUEST at T1; ACK; address unchanged; no traffic gap | capture + `DHCP` register log |
| N-3 | NET-01 | Block the server at T1 until T2, then allow | broadcast REQUEST at T2 (REBINDING); bound again | capture |
| N-4 | NET-01 | Server off until lease expiry | address dropped at expiry (UI shows no address); DISCOVER backoff 4…64 s; rebinds when server returns | capture, register log |
| N-5 | NET-01 | Cable unplug 5 s / 60 s / 10 min, replug | INIT-REBOOT REQUEST within 1 s of link up; same IP if lease valid; web back ≤ 5 s | `evidence/replug.csv` |
| N-6 | NET-01 | Static fallback enabled, DHCP server absent | `addr_source=static` after ≈ 3 min, UI labels it STATIC; switches to DHCP when server returns | register log |
| N-7 | NET-03 | MDIO readback after every reset in R-3 | PHY ID 0x001CC916, delays equal manifest values, link 1000/FD | `evidence/phy.jsonl` |
| N-8 | NET-04 | `host/fuzz_frames.py` (raw socket, Npcap): truncated IP/TCP/UDP/ICMP, bad checksums, bad IHL, fragments, TCP to closed port, SYN flood at 10 kpps for 10 s | board stays reachable; counters for each class increase; no other client loses its session | `evidence/fuzz.json` |
| N-9 | NET-05 | Saturate the slow-path RX FIFO (broadcast flood) | `RX_FIFO_DROP` counts; recovers; DHCP renewal still succeeds | counters |

## 4. Web interface (WEB-01..06)

| ID | Req | Procedure | Pass | Evidence |
|---|---|---|---|---|
| W-1 | WEB-01 | PC with Internet disabled opens `http://<ip>/` | Overview, Network, Sensors, Diagnostics, Journal all render; no external requests (DevTools network log) | HAR file |
| W-2 | WEB-02 | Five **independent browser instances** (separate profiles; ≥ 2 different browser engines) open the UI for **30 min** | every session's displayed sample age ≤ 2 s throughout | `host/browser_sessions.py` (Playwright, 5 separate browser contexts) → `evidence/web5_30min.csv` |
| W-3 | WEB-03/04 | During W-2 open a sixth browser | sixth gets HTTP 503 page with Retry-After, not a reset; first five unaffected | HAR of the sixth + W-2 log |
| W-4 | WEB-02/TEST-07 | Repeat W-2 for 5 min while each mandatory iperf3 mode runs | sample age ≤ 2 s; all five show the same job ID and state | `evidence/web5_during_iperf_<mode>.csv` |
| W-5 | WEB-06 | Two sessions press Start simultaneously | one job starts; the other gets explicit busy (409) shown in the UI | log |
| W-6 | WEB-06 | Oversized request (64 KiB header), too many header lines, long request line, oversized POST body, slowloris (1 byte/s), idle keep-alive, connection without request | 431 / 431 / 414 / 413 / 408 and close within 10 s / idle close at 30 s / close within 30 s; a 300-character header line is accepted; slot freed after every case | `host/http_abuse.py` → `evidence/http_abuse_<UTC>.json` |
| W-7 | WEB-05 | Inspect `/api/meta`, `/api/s`, `/api/id` (format: docs/03 §3.1) | every live value has unit, source and averaging in `/api/meta`, plus quality, calibration id and snapshot time `t` in `/api/s`; every unavailable one is `null` with a reason; no bare zeros for unsupported values; sample age `now − t` ≤ 2 s | JSON samples + checker `host/check_telemetry_schema.py` |

## 5. Time (TIME-01..04)

| ID | Req | Procedure | Pass | Evidence |
|---|---|---|---|---|
| T-1 | TIME-01 | Configure a LAN NTP server (e.g. the PC with w32time in server mode, or a Linux chronyd) | synced; server, stratum, last sync, offset, delay shown | UI JSON |
| T-2 | TIME-04 | Compare board UTC to a reference: the PC queries `/api/s` and timestamps with its own NTP-disciplined clock, 1000 samples. Board UTC at render = `time.utc_us + (now − t)` | report median and 95th percentile of `board_utc − pc_utc` with stated PC uncertainty. Target \|error\| ≤ 1 s | `host/time_accuracy.py` → `evidence/time_accuracy.csv` |
| T-3 | TIME-01 | Spoofed responses, with the PC as the board's NTP server (`net stop w32time` first): wrong origin timestamp, mode 3, version 2, short packet, wrong source IP, unsolicited reply, stratum 16, LI=3, zero transmit timestamp, transmit before receive, KoD RATE, KoD DENY (last) | each rejected: `time.cnt` rejected +1 with the expected `last_err`; accepted count unchanged; board UTC still within 2 s of the PC (each spoof is 1 h ahead); state `denied` after KoD DENY | `host/ntp_spoof.py` → `evidence/ntp_spoof_<UTC>.json` |
| T-4 | TIME-03 | Stop the NTP server for 2 h | state `holdover`, then `stale` beyond the configured bound; never shown as synced | UI log |
| T-5 | TIME-03 | Step the server time by +10 min | board applies the step, logs it, monotonic uptime is unaffected, running job durations unaffected | journal + register log |
| T-6 | TIME-01/03/04 | `fw/test/run_tests.ps1` (or `make test`): host unit tests of `fw/sntp.c`. Covers era handling at the 2036-02-07 NTP rollover and the 2038 Unix 32-bit rollover (fixed points and exchanges straddling both), exact µs round trip, request format, timeout backoff, offset/delay/uncertainty, step reporting, every rejection path, KoD RATE/DENY, and synced/holdover/stale aging | `test_sntp: N checks, 0 failures -> PASS` | `fw/test/test_sntp.log` |

## 6. Telemetry (MON-01..10)

| ID | Req | Procedure | Pass | Evidence |
|---|---|---|---|---|
| M-1 | MON-05 | Send exactly N frames of known size from the PC (`host/frame_count.py`) | RX frame and byte deltas match the documented byte basis | log |
| M-2 | MON-05 | Run TCP reverse at line rate ≥ 60 s (> 34 s byte-counter wrap) | 64-bit totals continuous; no negative or skipped deltas | `/api/ctr` log |
| M-3 | MON-06/09 | `host/cal_session.py` over the USART0 console. Meter at J6(10)/input at two supply points (e.g. 4.5 V and 5.2 V on a bench supply); fit; a third, unfitted point (e.g. 4.9 V) as the check; optional VDDA and temperature references; `cal save` | check-point error ≤ 50 mV (≈1 %), stated with the fit residual and the meter's own accuracy; record version, UTC, points and note visible in `/api/id` → `cal`; `/api/s` vin = console value; without a record, vin stays `na` | `evidence/cal_pa2.json` |
| M-4 | MON-07 | Without RT1 identification | RT1 temperature shows `na`, raw voltage `ok` | UI JSON |
| M-5 | MON-09 | Short PB1 to GND through 1 kΩ (or disconnect, if safe) | `fault`, value `null` | UI JSON |
| M-6 | MON-03 | GD32 CPU busy at idle, at 5 browsers, during iperf3 | reported, varies plausibly, definition shown | log |
| M-7 | MON-04 | Pico with writer-1.1, `P1` (heartbeat on GP2 → PA10); then unplug and replug it | `/api/id` `pico.q` `ok` with the Pico's version, clock and USB state; then `na` within 6 s of unplugging, and `ok` again; `pico.lines[1]` stays 0; nothing in `/api/s` changes and the console prints nothing for heartbeat lines | `/api/id` log, console log |
| M-8 | MON-10 | Read `/api/id` `mem` after boot; then corrupt one calibration copy with the SWD writer in the R0 scratch window, if the R0 plan allows it, and reboot | `jedec` `c84016`, `flash_bytes` 4194304, `rec`/`slots`/`web` agree with `flash_writer.py` read-back of the same areas; the corrupted copy drops out of `rec[2]`; `err` all 0 in normal running; SDRAM/display `na` | `/api/id` log + writer read-back |

## 7. Ping and iperf3 (TEST-01..08)

Mandatory iperf3 matrix — run by `host/iperf_matrix.ps1`, which records the complete command line, client version and `-J` output per run:

| ID | Command (BOARD = actual IP) | Duration | Pass |
|---|---|---|---|
| I-1 | `iperf3 -c BOARD -P 1 -t 30 -J` | 30 s | completes; JSON has sender+receiver sums; result recorded in board journal with same bytes (± last interval) |
| I-2 | `iperf3 -c BOARD -P 1 -t 30 -R -J` | 30 s | 〃; `retransmits` present |
| I-3 | `iperf3 -c BOARD -u -b 100M -l 1400 -t 30 -J` | 30 s | 〃; jitter/lost/packets from board |
| I-4 | `iperf3 -c BOARD -u -b 100M -l 1400 -t 30 -R -J` | 30 s | 〃 |
| I-5 | UDP forward/reverse stepped `-b` 200M…1000M in 100M steps | 30 s each | report goodput vs loss curve; goal ≥ 900 Mbit/s at low loss (state the loss) |
| I-6 | `-P 2`, `--bidir` | — | refused with a clear server error, board stays usable |
| I-7 | Second client during I-1 | — | client receives "server is busy" (ACCESS_DENIED) |
| I-8 | Ctrl-C the client mid-test; unplug the cable mid-test; kill the client process | — | board ends the job with reason, journal keeps a partial result, next test runs |
| I-9 | Board as client (UI) against `iperf3 -s` on the PC, TCP/UDP, both directions | 30 s | UI shows both endpoints, direction, results; PC server output agrees |
| P-1 | `ping -n 100 BOARD` and `ping -n 20 -l 1024 BOARD` | — | 0 % loss on idle LAN; 1025+ bytes counted as oversize drop |
| P-2 | UI ping to the PC, count 100, interval 100 ms. Before the GD32 firmware exists, the same FPGA registers can be driven with `host/rebuild_bridge.py ping --target <PC> --count 100 --interval-ms 100` (volatile bring-up, bridge-6.0) | — | sent/received/loss, min/mean/max RTT shown; compare with PC-side capture timing |

Goal checks for TEST-06 (I-1…I-5): publish the measured numbers whether or not they reach 850/900 Mbit/s, with the PC NIC, switch and CPU limits that were observed. A result is reported only with its `-J` file.

## 8. Journal (LOG-01..03)

| ID | Req | Procedure | Pass | Evidence |
|---|---|---|---|---|
| L-1 | LOG-01 | After the §7 matrix, export JSON and CSV | every job present with all LOG-01 fields; cancelled/failed jobs carry reasons | exports |
| L-2 | LOG-03 | 20 power cycles at random times during running jobs (relay-controlled supply), mixing ping and iperf3 jobs of 5–60 s | all completed summaries survive. Every interrupted job appears after the next boot with result `interrupted` (reason −2), filed under the boot it ran in. Its end time and totals are within 10 s of the cut (compare with the iperf3 PC log), and its interval detail is complete up to the last checkpoint. No job is missing, none is duplicated; the journal mounts every time. The same cases are first covered on the host by `fw/test/test_recovery.c` (B4 in the checklist) | `evidence/powercut.csv` + journal export |
| L-3 | LOG-02 | Generate 1200 short ping jobs without power cycles | the newest ≥ 1119 job summaries retained (the 1120-record minimum, one of them the BOOT record), without gaps; `/api/journal/info` states the minimum, the maximum and the basis | export |
| L-4 | LOG-03 | Verify factory, configuration and calibration areas unchanged after L-2/L-3 | byte-identical to pre-test dumps | hashes |

## 9. Endurance (section 10 acceptance)

Overnight run: five browsers, NTP, one 30 s iperf3 test every 5 min alternating modes, DHCP lease 10 min. Pass: no lost browser session, no stuck job, no journal gap, counters continuous.
