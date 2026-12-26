# MRV308_Rebuild — interfaces: FPGA registers, mailboxes, HTTP API, journal format

Status: **specification draft v0.2**, implemented in unsimulated RTL where a file is named. Addresses are byte addresses. Multi-byte values are big-endian on SPI (network order), matching the register dump style of the existing `MRV3` status packet.

## 1. SPI link (GD32 master, FPGA slave)

* Mode 3 (CPOL=1, CPHA=1), MSB first. Chip select PA4 → FPGA P8, active low. **MISO is high-impedance whenever CS is high** (shared bus with GD25Q32).
* SCK ≤ 10.5 MHz with high/low times ≥ 40 ns. The front end samples SCK/MOSI/CS through 2-flop synchronisers at 62.5 MHz and updates MISO right after each rising edge (`rtl/spi_regs_slave.v`). This supersedes the 125 MHz / 20.8 MHz figure in an earlier draft of architecture §6.
* A transaction starts at CS falling edge and ends at CS rising edge. Framing is compatible in spirit with the factory protocol (`0x53` read, `0x45` write, 16-bit address).

| Command | Bytes on MOSI | MISO | Effect |
|---|---|---|---|
| `0x53` READ | `53 AH AL 00` then N dummy bytes | N data bytes after the 4th byte | Reads from address A, auto-increment. FIFO ports (§2.9) do not increment and pop one byte per byte read |
| `0x45` WRITE | `45 AH AL` then N data bytes | ignored | Writes from address A, auto-increment. FIFO ports push one byte per byte written |
| `0x5A` SNAPSHOT | `5A` | — | Latches the 48-bit uptime into SNAP_UPTIME (0x0020), giving the GD32 an exact Δt for rate calculations. Atomicity of values comes from the read path instead: every 32-bit word is latched when its first byte is read, and 8-byte pairs (uptime, fast-path payload counters) are latched when the byte at the pair base is read. A full copy of every counter into a shadow bank was dropped because it would cost thousands of flip-flops |
| `0x3C` EVENTS | `3C 00` | 2nd byte = event bits | Read-and-clear the event register in one 2-byte transaction (polled ≥ 1 kHz) |

Implemented by `rtl/spi_regs_slave.v` (front end + command decoder + generic register bus) and the register file in `rtl/mrv308_rebuild_top.v`.

## 2. Register map

**The authoritative map is the header comment of `rtl/mrv308_rebuild_top.v`**, which the read and write decoders implement. The subsections below explain the registers. Where an address here differs from that header, the header wins. Differences from this draft: DHCP `BAD_RX` is at 0x0180; the TCP command registers sit at 0x0480–0x0492 (TX_COMMIT 0x0490, CMD 0x0491, CMD_BUSY 0x0492); the full counter list is at 0x0200–0x0260; the fast-path registers are at 0x0800–0x088C; CLOCK_STATUS is at 0x0014 (write to clear the sticky bits); EVENTS is at 0x0028.

### 2.1 Identity and status, 0x0000–0x003F (read-only)

| Addr | Size | Name | Meaning |
|---|---:|---|---|
| 0x0000 | 4 | MAGIC | `4D 52 42 31` "MRB1" |
| 0x0004 | 4 | BUILD_ID | Build-script value; equals manifest slot `build_id` |
| 0x0008 | 4 | BUILD_UNIX | Build time, Unix seconds |
| 0x000C | 2 | FEATURES | b0 port2 profile, b1 diagnostic profile, b2 fast path, b3–b6 TCP slots−1 |
| 0x000E | 2 | STATIC_LE | Post-route LE from build report, written into ROM by build script |
| 0x0010 | 1 | STATIC_EBR | Post-route EBR |
| 0x0011 | 1 | STATIC_PLL | PLLs used |
| 0x0012 | 2 | RESET_EPOCH | Increments on each FPGA network reset release |
| 0x0014 | 1 | CLOCK_STATUS | b0 PLL lock, b1 PLL lost since last read (sticky), b2 rx_clk alive, b3 rx_clk lost (sticky) |
| 0x0018 | 6 | UPTIME_US | 48-bit µs since configuration (shadow) |
| 0x0020 | 1 | EVENTS | Same as `0x3C` command, without clearing |

### 2.2 Network configuration, 0x0100–0x013F (read/write, GD32 writes at boot)

| Addr | Size | Name |
|---|---:|---|
| 0x0100 | 6 | MAC |
| 0x0106 | 1 | NET_CTRL: b0 network enable (reset release), b1 static fallback enable, b2 static-only, b3 link up (from GD32 MDIO poll), b4–5 speed 0=10/1=100/2=1000, b6 full duplex |
| 0x0107 | 1 | HOSTNAME_LEN, **read-only** (14) |
| 0x0108 | 32 | HOSTNAME, **read-only**: the `dhcp_client` build parameter `MRV308_Rebuild`, readable so the GD32 can show and journal the exact name it advertises. A constant costs fewer LE than a writable register and cannot be silently substituted (NET-06) |
| 0x0128 | 4 | STATIC_IP |
| 0x012C | 4 | STATIC_MASK |
| 0x0130 | 4 | STATIC_GW |
| 0x0134 | 2 | DHCP_BOOT_COUNT (XID seed) |

### 2.3 DHCP / address status, 0x0140–0x017F (read-only, shadow)

`STATE` (0 INIT, 1 SELECTING, 2 REQUESTING, 3 BOUND, 4 RENEWING, 5 REBINDING, 6 INIT_REBOOT, 7 STATIC), `ADDR_SOURCE` (0 none, 1 DHCP, 2 static fallback), `IP`, `MASK`, `GW`, `DNS`, `NTP` (option 42 first address or 0), `SERVER_ID`, `LEASE_S`, `T1_LEFT_S`, `T2_LEFT_S`, `LEASE_LEFT_S`, counters `DISCOVER_TX`, `OFFER_RX`, `REQUEST_TX`, `ACK_RX`, `NAK_RX`, `BAD_RX` (24-bit each).

### 2.4 Counters, 0x0200–0x02FF (read-only, shadow)

Byte basis (MON-05): **`*_BYTES` count Ethernet frame bytes from destination MAC through FCS inclusive; preamble, SFD and IFG are excluded.** Payload goodput is counted separately by the fast path.

| Name | Width | Counts |
|---|---:|---|
| RX_FRAMES_OK, RX_BYTES_OK | 24, 32 | good frames accepted by MAC |
| RX_FCS_ERR, RX_ERR_OTHER, RX_OVERSIZE | 24 | MAC-level errors |
| RX_FIFO_DROP | 24 | slow-path FIFO full |
| RX_FASTPATH_FRAMES | 24 | diverted to fast path |
| TX_FRAMES, TX_BYTES | 24, 32 | sent by MAC |
| ARP_RX, ARP_TX, ARP_FAIL | 24 | |
| IP_RX_BAD_HDR, IP_RX_BAD_CSUM, IP_RX_FRAG_DROP | 24 | fragments are not reassembled; counted and dropped |
| ICMP_ECHO_RX, ICMP_ECHO_TX, ICMP_DROP_BUSY, ICMP_RX_OVERSIZE | 24 | |
| UDP_RX, UDP_RX_NOPORT, UDP_MBX_DROP | 24 | |
| TCP_RX, TCP_RX_BAD_CSUM, TCP_RX_NOSLOT, TCP_RST_TX, TCP_RETX, TCP_BUSY_503 | 24 | |
| SLOWPATH_BUSY_CYCLES, FASTPATH_TX_BUSY_CYCLES | 32 | busy cycles per window; ratio definition in §2.10 |
| RX_FIFO_HWM, TX_FIFO_HWM | 16 | high-water mark in bytes since last read (clear on read) |

### 2.5 TCP slots, 0x0400–0x04FF (8 × 32 bytes)

Implemented by `rtl/tcp_engine.v`. Slot roles are fixed by index: 0–5 HTTP, 6 iperf3 control, 7 iperf3 data.

**Always-visible status, all 8 slots** (from flip-flop shadows; polled cheaply), per slot `n` at `0x0400 + 8n`:

| Off | Size | Field |
|---|---:|---|
| 0 | 1 | STATE: 0 CLOSED, 1 SYN_SENT, 2 SYN_RCVD, 3 ESTABLISHED, 4 FIN_WAIT_1, 5 FIN_WAIT_2, 6 CLOSE_WAIT, 7 CLOSING, 8 LAST_ACK, 9 TIME_WAIT, 10 FASTPATH |
| 1 | 1 | FLAGS (sticky until ACK_EVENT): b0 peer FIN seen, b1 reset by peer, b2 timed out / aborted, b4 connected (new), b5 closed. A CLOSED slot is reused only after the GD32 clears its flags |
| 2 | 2 | RX_AVAIL (0..512, bytes waiting for the GD32; excludes the FIN) |
| 4 | 2 | TX_FREE (0..1024; non-zero only in ESTABLISHED/CLOSE_WAIT before CLOSE) |

**Detail window** at `0x0440` (valid after a SELECT command): `SLOT`, `STATE`, `PEER_IP`, `PEER_PORT`, `LOCAL_PORT`, `SND_UNA`, `SND_NXT`, `RCV_NXT`, `PEER_WND` (raw), `PEER_WS`, `PEER_MSS`, `RETX_COUNT` (saturating), `OUR_WS`. The GD32 uses it for HTTP logging, for the iperf3 peer check, and to arm the fast path with the slot-7 sequence numbers.

**Command** at `0x0480`: write `CMD_IP` (4), `CMD_PORT` (2), `CMD_LPORT` (2), `FP_SND_NXT` (4), `FP_RCV_NXT` (4) as needed, then `CMD` = `{slot[2:0], code[2:0]}`. Read `CMD_BUSY`; one command is latched at a time.

| Code | Command | Effect |
|---|---|---|
| 1 | CLOSE | FIN after the queued TX data (SYN_RCVD/ESTABLISHED/CLOSE_WAIT) |
| 2 | ABORT | RST (SYN_SENT: just closed) |
| 3 | CONNECT | Active open from a free slot to CMD_IP:CMD_PORT from CMD_LPORT; slot 7 offers window scale 7 |
| 4 | ACK_EVENT | Clear FLAGS; a CLOSED slot becomes free |
| 5 | SELECT | Copy the slot into the detail window |
| 6 | FP_HANDOFF | Slot 7 ESTABLISHED → FASTPATH (slow path ignores its segments) |
| 7 | FP_RESUME | FASTPATH → ESTABLISHED with SND = FP_SND_NXT, RCV = FP_RCV_NXT, sends an ACK |

Listeners (write, 0x0500): `HTTP_PORT` (default 80), `IPERF_PORT` (5201), `LISTEN_EN` bits, `DATA_EXPECT` (set by the GD32 after sending iperf3 CREATE_STREAMS: the next SYN to IPERF_PORT from the control peer goes to slot 7). Timeouts (write, 0x0508): `IDLE_NEW_MS` (5000), `IDLE_KEEPALIVE_MS` (30000), `RTO_INIT_MS` (200), `RTO_MAX_RETRIES` (6).

Beyond capacity the engine answers statelessly: HTTP gets `503` + `Retry-After: 2` + a self-refreshing page (`rtl/busy503.txt`, 239 bytes), iperf3 gets the single byte 0xFF (ACCESS_DENIED), each followed by FIN. Counters: `TCP_RX`, `TCP_RX_BAD`, `TCP_RX_NOSLOT`, `TCP_RX_OOO`, `TCP_TX`, `TCP_RST_TX`, `TCP_RETX`, `TCP_BUSY`, `TCP_BUSY_DROP`, `TCP_ACCEPT`.

### 2.6 UDP mailbox, 0x0600–0x063F

`PORT_A`, `PORT_B` (registered local ports, 0 = off), `RX_COUNT` (datagrams waiting), `RX_HDR` (peer IP, peer port, local port, length — read before the payload), `TX_HDR` (write peer IP, peer port, local port, length, then push the payload, then write `TX_GO`).

### 2.7 Ping, 0x0700–0x077F

Write: `TARGET_IP`, `ID`, `SIZE` (8..1024), `COUNT` (1..1000), `INTERVAL_MS` (≥ 10), `TIMEOUT_US` (≤ 5 000 000), `GO`/`STOP`. Implemented by `rtl/icmp_engine.v`, which also reports duplicate, late and ring-overflow counts. Read: `STATE`, `SENT`, `RECEIVED`, and a 32-entry result ring: `SEQ`, `RTT_US` (32-bit, 0xFFFFFFFF = lost). The GD32 drains the ring at ≥ 1 Hz and computes min/mean/max/loss.

### 2.8 Fast path, 0x0800–0x08FF

Implemented by `rtl/fast_path.v` (simulated: `tb/run_fast_path.ps1`, 345 checks, 2026-12-05; not run on hardware).

**Configuration** (write while `ENABLE` = 0; held constant while enabled): `MODE` (1 TCP sink, 2 TCP source, 3 UDP sink, 4 UDP source), `LOCAL_MAC`, `PEER_MAC` (from the ARP cache), `LOCAL_IP`, `PEER_IP`, `LOCAL_PORT`, `PEER_PORT`. TCP modes also take `SND_NXT` and `RCV_NXT` (slot 7 detail window), `MSS` (source segment payload, ≤ 1460), `PEER_WS`, `OUR_WS` (slot 7 `OUR_WS`), `PEER_WND` (raw) and `WIN_CAP` (source in-flight cap, default 256 KiB). UDP modes take `UDP_LEN` (16–1472), `RATE_Q16` (= bits/s × 65536 / 10⁹, i.e. bytes per 8 ns cycle in Q16; 0 = unlimited), `PCOUNT64` and `UDP_SEC0` (seconds field of the first datagram). `MAX_MS` is a hardware duration bound (0 = none).

**Read-back (2026-12-05):** only the `MODE` word (0x0800) reads back, because `fw/jobs.c` checks it. Since LE cut #5, it returns only `MODE[2:0]` (bits 26:24); the FLAGS and PEER_WS bytes of the same word read 0. **TX decision latency:** the fast-path TX side acts on registered copies of its window, timer and mailbox terms. A send, ACK, retransmit or stop decision can therefore come up to about 6 tx_clk cycles (≈ 50 ns) after the event that causes it. It is never taken on stale data. 0x0804–0x0837 are write-only and read 0; dropping them from the read mux was part of the LE cut (docs/01 §8.7). The age timers limit `RTO`, ACK delay and the 1 s drain bound to < 2²¹ µs (≈ 2.1 s); the defaults are far below that.

**Control:** `ENABLE` (level) and `STOP` (pulse). Sequence:

1. tcp_engine SELECT slot 7, then write the configuration.
2. tcp_engine FP_HANDOFF.
3. `ENABLE` = 1, then iperf3 TEST_START / TEST_RUNNING.
4. On TEST_END (or a UI cancel), pulse `STOP` and wait for `STATE` = STOPPED.
5. Read the results.
6. tcp_engine FP_RESUME with `SND_MAX` and `RCV_NXT`.
7. `ENABLE` = 0.

In TCP source mode, STOP first enters DRAINING: no new data, retransmission continues until everything is acknowledged or 1 s passes, so the slow path never resumes behind a hole.

**Status** (refreshed continuously; the RX-side and TX-side groups are each one atomic sample):

| Group | Fields |
|---|---|
| TX side | `STATE` (0 idle, 1 running, 2 draining, 3 stopped), `STOP_REASON` (1 host, 2 duration bound, 3 link down, 4 peer RST, 5 RTO exhausted, 6 disabled while running), `SND_UNA`, `SND_MAX`, `TX_PAYLOAD` (40-bit; unique TCP payload sent, or UDP payload), `TX_FRAMES`, `RETX_SEGS`, `FAST_RETX` (3-dup-ACK events), `RTO_EVENTS`, `TX_BUSY_CYCLES` (125 MHz cycles owning the MAC) |
| RX side | `RCV_NXT`, `RX_PAYLOAD` (40-bit; in-order TCP payload accepted, or UDP payload), `RX_FRAMES` (diverted), `RX_OOO`, `RX_BAD` (IP/L4 checksum, length, FCS), `UDP_PACKETS`, `UDP_LOST`, `UDP_OOO`, `JITTER_Q16` (µs × 65536) |

iperf3 result mapping (`fw/iperf3_ctrl.c`): `bytes` = TX_PAYLOAD as sender, RX_PAYLOAD as receiver; `retransmits` = RETX_SEGS; UDP receiver `packets` = UDP_PACKETS + UDP_LOST, `errors` = UDP_LOST, `jitter` = JITTER_Q16 / 65536 µs.

**Diversion rule.** Only frames of the configured 4-tuple are removed from the slow-path stream, and for TCP only those without SYN/FIN/RST/URG. A FIN arriving during the test therefore reaches the slow path, which ignores it while the slot is in FASTPATH; the peer retransmits it after the resume. A RST also stops the fast path. All other frames pass unchanged with a fixed 56-cycle (448 ns) delay.

### 2.9 FIFO ports

| Address | Direction | Content |
|---|---|---|
| 0x1000 + 0x100·n | read | TCP slot n RX ring (pops) |
| 0x1000 + 0x100·n | write | TCP slot n TX ring (pushes). Pushed bytes are **not sent** until the GD32 writes slot n to `TX_COMMIT` (0x0490) or issues CLOSE, so a response pushed byte by byte over SPI leaves as MSS-sized segments, not one segment per byte |
| 0x1800 | read | UDP mailbox RX payload |
| 0x1800 | write | UDP mailbox TX payload |

### 2.10 Activity ratio definitions (MON-02)

* `slow_path_busy = SLOWPATH_BUSY_CYCLES / (62.5e6 · Δt)`: fraction of core_clk cycles in which the slow-path RX parser or TX builder held a frame. Δt is the GD32 poll interval measured with `UPTIME_US`, normally 1 s.
* `fast_tx_busy = FASTPATH_TX_BUSY_CYCLES / (125e6 · Δt)`: fraction of gtx_clk cycles in which the fast generator owned the MAC.
* `link_tx_util = (TX_BYTES_Δ + 20 · TX_FRAMES_Δ) · 8 / (link_speed · Δt)`, where 20 = preamble + SFD + IFG. This is labelled MAC traffic rate and kept separate from goodput (NET-05).

None of these is presented as "FPGA load %" (MON-01).

## 3. HTTP API (GD32)

Implemented in `fw/http.c`, `fw/telemetry.c` and `fw/jobs.c`; the UI is `web/index.html`. Every JSON document rendered at request time must fit the HTTP body area of the 8 KiB GD32: `RESP_MAX − BODY_OFF` = 1176 bytes. That limit decides how the API is split. Static text is never rendered into SRAM. The UI page streams from external Flash, and `/api/meta` streams from a constant in MCU Flash.

| Method / path | Purpose | Worst-case size |
|---|---|---|
| `GET /` | Single-page UI, gzip from PART_WEB (`Content-Encoding: gzip`, `Cache-Control: max-age=60`). Sets the `sid` cookie. If no valid `MRW1` image is installed, a built-in fallback page is served. | 14 KB gzip today |
| `GET /api/meta` | Static metadata, fetched once per page load. It holds units, sources, averaging, definitions of every ratio and rate, N/A reasons, quality and calibration texts, journal column names, and names for kinds, results, reasons and DHCP states. The source is `fw/api_meta.json`, and `fw/gen_meta.ps1` regenerates `api_meta.inc` from it. | 6.2 KB, streamed |
| `GET /api/s` | Live telemetry, polled every 1 s: snapshot time, render time, NTP state, address, link, MAC rates, FPGA clocks and slow-path busy, GD32 busy and stack, analog values, current job. `time.cnt` = [accepted, rejected, timeouts, last_err] SNTP replies, with error names in `/api/meta` → `sntp_errors`. Details in §3.1. | ~1110 B |
| `GET /api/id` | Identity and configuration, polled every 15 s and whenever the IP changes. It gives MAC, FPGA build, static LE/EBR/PLL (from the FPGA's own words if built in, else from the booted slot's "MRS1" header, else null), `fpga.img` (timing gate of the booted image: `rel` timing accepted, `relw` accepted with board-checked timing waivers (2026-12-06), `diag` not accepted, `test` R-4 image, null without a valid header; docs/02 §3), reset epoch, firmware, reset cause, boot ID, address, DHCP lease, configured NTP server, PHY status. Also `cal`: calibration record version, flags (b0 VDDA, b1 board input, b2 GD32 temperature), save time, PA2 point count, fit residual, and note (meter / operator). Also `pico` (MON-04, §3.2) and `mem` (MON-10, §3.3). | ~900 B typical, 1157 B worst case of 1175 (test V1) |
| `GET /api/ctr` | 64-bit counter totals. The UI computes per-second rates from successive samples and fetches this only while the Network view is open. | ~1000 B |
| `GET /api/ctr2` | MON-05 protocol counters kept by the soft-CPU firmware, as 64-bit totals: DHCP DISCOVER/OFFER/REQUEST/ACK/NAK/bad, ICMP echo rx/tx and drops (busy, oversize, bad checksum). Names in `/api/meta` → `ctr2`. | ≤ 600 B |
| `GET /api/job` | Current job (the same object as `/api/s` → `job`). | 260 B |
| `POST /api/job` | Start a ping or iperf3-client job. Body ≤ 256 B: `{"kind":"ping","target":"192.168.1.32","count":10,"size":56,"interval_ms":1000,"timeout_ms":1000}` or `{"kind":"iperf3","peer":"192.168.1.32","port":5201,"proto":"tcp","reverse":false,"duration_s":30,"len":131072,"bitrate":100000000}`. Responses: 200 `{"ok":true,"job":{…}}`, 409 `{"busy":true,"job":{…}}`, 400 `{"error":…}`. | — |
| `POST /api/job/stop` | Cancel the running job, whoever started it. | — |
| `GET /api/journal?before=<seq>&n=<≤6>` | Summaries, newest first, as compact rows whose column names are in `/api/meta` → `journal_cols`. `next` is the cursor for the next (older) page. The page also stops early if the buffer is nearly full (row ≤ 238 B). The UI builds "load all", filtering and the JSON/CSV exports in the browser, so no streaming export is needed. | ≤ 1176 B |
| `GET /api/journal/rec?seq=N` | Full summary of one job: everything LOG-01 records, including builds, ports, end UTC, monotonic times, parameters, before/after counters, and the peer iperf3 version. | 952 B |
| `GET /api/journal/ivl?seq=N&from=K` | 1 s interval samples K+1 … K+40 of that job, as `[[t_s, bytes], …]`, read from its CHECKPOINT records starting at `det_seq`. `next` is the following `from`, or null at the end. `complete:false` if the detail ring has overwritten samples or a checkpoint was lost. The last sample holds the bytes from the last full second to the fast-path stop (it may be shorter than 1 s), so the samples add up to `bytes`. The UI pages through all of them. | ~750 B |
| `GET /api/journal/info` | Retention limits, overwrite policy, record counts, CRC errors at mount, maximum tail loss. | — |

Request limits, enforced by `fw/http.c`:

* The request line may be up to 63 characters; longer gets 414. The path buffer is 48 bytes, and the longest path the UI builds is 34.
* The whole head may be up to 4096 bytes and 40 lines; more gets 431.
* Longer header lines are truncated to their first 63 characters, not refused. Browsers routinely send `User-Agent`, `Accept` and `sec-ch-ua` lines over 100 characters, and only the prefixes of `Content-Length`, `Connection` and `Cookie` are needed.
* POST body may be up to 256 bytes; larger gets 413. `Content-Length` must be plain digits and appear once; anything else (`-1`, `5, 5`, a duplicate) gets 400, and so does `Transfer-Encoding`. A length never wraps: `4294967297` gets 413, not a 1-byte body.
* The first error found decides the status, so an over-long request line gets 414 even though its truncated copy is malformed. Every error status closes the connection; so does a GET that carries a body, because its unread body would otherwise be read as the next request.
* The whole request (head and body) must arrive within 10 s of its first byte, or the server answers 408 and closes. A trickling client never looks idle to the TCP engine, so its 30 s idle timer alone would let a slowloris hold a slot indefinitely.
* A POST body waits in the slot's 512 B RX ring until it is complete; only then is it copied into the shared response buffer. A client that trickles its body therefore never blocks other slots' responses.
* A peer that takes no response byte for 5 s (zero window) is aborted. Otherwise it would hold the shared buffer, and with it every other slot's JSON, for as long as the TCP engine keeps the connection.
* `POST /api/job` fields are checked before a job starts. Numbers must be plain non-negative integers within the field's width (16-bit for `count`, `size`, `interval_ms`, `port`), so 65546 gets 400 instead of silently becoming 10. Addresses must be exactly `"a.b.c.d"`. `proto` must be `tcp` or `udp` and `reverse` must be `true` or `false`. A POST without a body gets 400. Invalid fields get 400 `{"error":"invalid job parameters"}`.
* Host unit tests: `fw/test/test_http.c` (H1–H18) covers all of the above, without a board.

Concurrency rules (WEB-04, WEB-06):

* One job at a time. A second `POST /api/job` returns `409 Conflict` with the running job, and the UI shows that as an explicit "busy" message.
* A PC-initiated iperf3 test (board as server) is a job too, visible to every session with the same ID. An iperf3 client that connects while any job runs receives `ACCESS_DENIED` (−1), exactly like a busy stock iperf3 server.
* Session identity is a random `sid` cookie set by `/`. It is recorded as the job initiator (`init` / `initiator`) and is not authentication.
* The UI keeps one request in flight per browser through a FIFO queue. That keeps a browser on one keep-alive connection, so five browsers fit the six HTTP slots. A seventh connection gets the FPGA's stateless 503; the UI then shows a "busy, retrying" banner and backs off for 2–8 s with jitter.
* The UI polls `/api/s` every 1 s. Journal and job requests share the same queue, so telemetry stays at most one request behind during a full journal load.

### 3.1 Telemetry value convention (WEB-05, MON-09)

Static properties (unit, source, averaging, label, N/A reason) are in `/api/meta`. Per-sample properties are in `/api/s`. Live analog values are arrays:

```text
"sens": {"t": <snapshot µs>, "vdda": [3.297, 1490, "est", "vref-nominal"], "vin": [null, null, "na", null], ...}
           value (null if q is fault/na) ─┘     │      │        └─ calibration id (texts in /api/meta "cal")
                                    raw 12-bit ─┘      └─ quality
```

`q` is one of:

* `ok`: valid.
* `est`: valid, but uses the nominal reference.
* `uncal`: typical formula, not calibrated for absolute value.
* `stale`: the board's poll gap exceeded 10 s, so that interval is not trusted.
* `fault`: acquisition error, or an input at full scale (any of the 16 samples at 4095, so the reading only says "at least VDDA"). Value and raw are `null`; a fault is never converted into an engineering value.
* `na`: not available, with the reason in `/api/meta`.

Fixed N/A items carry their reasons in `/api/meta` → `na`: RT1 temperature, FPGA and PHY temperature, SDRAM, display. They are never shown as 0. The Pico is not a fixed N/A item: it is reported in `/api/id` when its heartbeat is present (§3.2).

Times:

* `t` is the board monotonic time of the 1 s snapshot, in µs.
* `now` is the board time when `/api/s` was rendered. The UI computes sample age as `(now − t)/1000 + ms since received`, shows it in the header, and publishes it as `body[data-sample-age-ms]` for `host/browser_sessions.py`.
* `time.utc_us` refers to `t` and is present only when the state is `synced` or `holdover`, or `denied` after an earlier sync (that time free-runs as holdover). Otherwise the UI shows "wall time invalid" and the uptime. A sync can be newer than the snapshot `t`; its `age_s` is then 0.
* `link`: `up`, `mbps` and `fdx` are `null` when the PHY is not readable (`q` = `fault`); `mbps` and `fdx` are `null` while the link is down.
* `vdda` = VREFINT × 4095 / raw17. Node voltages (`pa2`, `pb0`, `rt1_node`) = VREFINT × raw / raw17. VREFINT is the nominal 1.200 V until `cal vdda`, so until then all of these are `est`.
* Host unit tests: `fw/test/test_telemetry.c` (V1–V12) renders every document with the real calibration, SNTP and `/api/meta` code and checks the rules above.
* The local display zone is `time.tz_min`: default +180 (Europe/Moscow), not the browser's zone. Journal times are stored in UTC.

Initial availability from the preliminary report:

| Metric | Initial `q` | Reason |
|---|---|---|
| Board input voltage (PA2 × divider) | `na` until a meter calibration is stored (`cal pa2`, ≥ 2 points, `fw/calib.c`); then `ok` with calibration id `pa2-div`, or `fault` on an ADC error | the divider is only estimated at one point (~4.92) |
| PA2 node voltage | `est` (vs nominal VREFINT); `ok` after `cal vdda` | the part's VREFINT error (about 1 %) |
| GD32 VDDA (VREFINT) | `est` | nominal 1.2 V reference |
| GD32 internal temperature | `uncal` | GigaDevice warns of a large offset |
| RT1 node | volts `est` (`ok` after `cal vdda`); temperature `na` | sensor curve unknown |
| PB0/J12(2) | volts `est` (`ok` after `cal vdda`) | purpose unknown |
| FPGA/PHY temperature, FPGA/PHY rails | `na` | no verified sensor path |
| Pico | `na` until a valid heartbeat; `ok` while one arrived < 6 s ago | service interface, reports its own figures (§3.2) |
| CPU busy (GD32) | `ok` | WFI-cycle measurement |
| SDRAM, display datapath | `na` | not instantiated |

### 3.2 Pico service interface (MON-04)

The Pico is optional. The product never polls it, and its absence changes nothing but `pico.q`.

**Heartbeat.** When the operator enables it, the Pico writer (`pico_writer/writer.c`, writer-1.1, command `P1`; default off) sends one line every 2 s to the GD32 console. It goes GP2 → PA10 at 115200 8N1:

```text
@pico <version ≤15> <clk_hz> <usb 0|1> <activity> <ram_free> *<XX>\r      XX = 8-bit sum (hex) of every character before " *"
```

The Pico drives GP2 only while the heartbeat is on, no Flash session is open and NRST is released; otherwise GP2 is an input.

**Parsing.** `fw/pico.c` takes every console line that starts with `@pico `. It never echoes them and never treats them as commands. A line is rejected and counted (`lines[1]`) if any of these hold:
* the checksum is wrong;
* a field is missing, or not a number;
* `usb` is not 0 or 1;
* the version is longer than 15 characters;
* a number does not fit 32 bits.

A rejected line changes no figure. The console is interrupt-driven, with a 128-byte RX ring and an overrun counter (`fw/hal.c`), so a heartbeat arriving during a slow pass is not lost.

**`/api/id` → `pico`:**
* With a valid heartbeat < 6 s old: `q:"ok"`, `ver`, `clk_hz`, `usb`, `act`, `ram_free`, `age_ms`.
* Otherwise: `q:"na"`.
* Always: `lines:[valid, rejected]`.

These are the Pico's own figures. They never appear in `/api/s` `sens`, and are never shown as a board rail or temperature. Tests: `fw/test/test_telemetry.c` V11 and `fw/test/test_main.c` M8.

### 3.3 Memory status (MON-10)

`fw/store.c` `store_scan()` runs once at boot, after the records load. It reads:
* the JEDEC ID;
* both copies of the manifest, configuration and calibration records (magic + CRC-32C);
* the stored manifest;
* the whole web image, to check its CRC-32C.

Every later record write re-reads the copies it touched. A manifest write re-reads the manifest, so a failed write shows what the Flash holds, not what RAM wanted. `/api/id` never reads Flash itself.

`/api/id` → `mem`:

| Field | Meaning |
|---|---|
| `jedec` | the 0x9F answer, 6 hex digits |
| `flash_bytes` | 2^(capacity byte) from the JEDEC ID; `null` if implausible (dead bus, 000000/ffffff). Never a nominal 4 MiB |
| `flash_q` | `ok` = GD25Q32 `c84016`; `unexpected` = another part; `fault` = no plausible answer |
| `rec` | [manifest, config, calibration] valid copies: b0 copy A, b1 copy B |
| `slots`, `active` | [[state, bytes], [state, bytes]] from the stored manifest (state names in `/api/meta` → `mem.slot_states`); `slots:null` and no `active` without a valid manifest |
| `web`, `web_len` | `ok` = header and CRC verified, `crc` = mismatch, `none` = no valid header; gzip bytes |
| `journal` | [summary records valid, summary CRC errors at mount, detail records valid, detail CRC errors at mount] |
| `err` | since boot: [program/erase refused outside 0x300000–0x3FFFFF or misaligned, WEL not latched, busy timeout, record read-back mismatch] |

These areas are static and are described in `/api/meta` → `mem`:
* rebuild area: 0x300000–0x3FFFFF;
* factory area: 0x000000–0x2FFFFF, never written.

SDRAM and the display datapath are not instantiated. They are fixed N/A items in `/api/meta` → `na`, with no utilisation figure. Tests: `fw/test/test_store.c` S13 and `fw/test/test_telemetry.c` V12.

## 4. Journal record (LOG-01)

`JOB_SUMMARY` payload, 208 bytes, packed and little-endian, inside a 256-byte record. This is `jsum_t` in `fw/jobs.c`:

```text
u32 job_id  u32 boot_id  u32 fpga_build  u32 mcu_build
u8  kind (1 ping, 2 iperf3-server, 3 iperf3-client)   u8 proto (1 icmp, 6 tcp, 17 udp)
u8  dir (1 = board sends; always 1 for ping)          u8 result (0 done, 1 failed, 2 cancelled, 3 interrupted)
i16 reason (-2 interrupted, -1 cancelled by user, else IPERF3_FAIL_*; names in /api/meta "reasons")
u32 initiator (sid, 0 = PC-initiated iperf3)
u32 local_ip  u32 peer_ip  u16 local_port  u16 peer_port
                                          (control connection; local_port 5201 as server, the board's
                                           own port as client, 0 for ping)
i64 start_utc_us  i64 end_utc_us  u8 utc_valid (0 invalid, 1 synced, 2 holdover)
u64 start_mono_us  u64 end_mono_us        (throughput jobs: start = fast path armed, the same instant
                                           on both clocks; ping / jobs never armed: the request)
u32 time_s  u32 len  u64 bitrate          (requested parameters)
u64 bytes (payload)  u32 packets  u32 lost  u32 ooo  u32 jitter_q16_us  u32 retx
u32 rtt_min_us  u32 rtt_mean_us  u32 rtt_max_us  u32 ping_sent  u32 ping_recv
u8  link_speed  u8 duplex
u32 ctr_before[6]  u32 ctr_after[6]       (rx_frames, tx_frames, rx_fcs, rx_fifo_drop, tcp_retx, arp_fail)
u16 nsamples  u8 detail_available
char peer_version[16]
u32 det_seq                               (first CHECKPOINT record of the job in the detail ring, 0 = none)
```

`CHECKPOINT` payload, 184 bytes, detail ring. This is `jckpt_t` in `fw/jobs.c`:

```text
u32 job_id  u32 fpga_build
u8  kind  u8 proto  u8 dir  u8 final      (final = written at the end with the remaining samples)
u16 first  u16 count                      (s[0..count-1] = payload bytes of seconds first+1 .. first+count)
u32 initiator  u32 peer_ip  u16 peer_port  u16 pad
i64 start_utc_us  u8 utc_valid  u8 pad[3]
u64 start_mono_us  u64 now_mono_us
u32 time_s  u32 len  u64 bitrate
u64 bytes  u32 packets  u32 lost  u32 ooo  u32 jitter_q16_us  u32 retx     (totals so far)
u32 ping_sent  u32 ping_recv  u32 rtt_min_us  u32 rtt_max_us  u32 rtt_mean_us
u32 ctr_before[6]
u32 s[10]                                 (per-second payload bytes, each modulo 2^32)
```

**When checkpoints are written.** One when a job starts running, then one per 10 s (throughput jobs: after every 10 one-second samples), and a final one at the end if samples remain. A job's checkpoints are consecutive in the detail ring from `det_seq`, because only one job runs at a time and nothing else writes that ring. Detail is written before the summary, so a summary never points at detail that does not exist.

**Interrupted jobs.** After a power cut, the summary is rebuilt from the last checkpoint (docs/02 §6). In `/api/journal/rec` such a summary has result `interrupted`, reason −2, and `null` for `local`, `link_speed`, `duplex` and `ctr_after`.

There is also a `BOOT` record per boot. The type-2 `JOB_INTERVALS` record is no longer written.
