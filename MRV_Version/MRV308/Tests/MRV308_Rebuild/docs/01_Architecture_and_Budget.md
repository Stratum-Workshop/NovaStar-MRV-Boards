# MRV308_Rebuild — architecture and resource budget (DEL-02 design input)

Status: **design, not measured.** Written 2026-12-03 on a machine without HqFPGA, a simulator or the board. Every LE/EBR figure below that is not quoted from an existing build log is an *estimate to be replaced by a measurement* (OPT-03). No requirement in Requirements.md is claimed as met by this document.

## 1. Facts this design is built on

| Fact | Source |
|---|---|
| FPGA U1 SL2-12E-8F256C: 12032 LE, 48 EBR of 9 Kbit (8192 data bits) each, 2 PLL | Requirements ARC-01; Sealion 2000 data sheet §memory |
| Existing diagnostic build: 7968 LE, 9 EBR, 1 PLL; without frame capture 7478 LE, 7 EBR | OPT-02, `dhcp_fpga_2026-12-03/build*.log` |
| Existing core clock: 62.5 MHz, 8-bit AXI-Stream (verilog-ethernet `udp_complete`). MAC/GMII at 125 MHz. Setup WNS 755 ps, hold WNS 80 ps (internal STA only) | `DHCP_ETHERNET_REPORT_RU.md`, `rtl/mrv308_ip.v` |
| E1 receives 25 MHz CLKOUT from U6; PLL makes 125 MHz | same |
| GD32F330G8U6: Cortex-M4, 64 KiB Flash, 8 KiB SRAM | GD32F330 data sheet |
| GD32 ↔ FPGA: SPI0 PA5 SCK→M6, PA7 MOSI→L6, PA6 MISO←N5, **PA4 → P8 = FPGA chip select** (factory firmware uses it) | `SWD_PICO_REPORT_RU.md`, `REPORT_RU.md` |
| Same SPI0 bus also drives external Flash GD25Q32 (4 MiB), CS = PA15 | same |
| GD32 configures the FPGA in Passive Serial: PB4 = DCLK (also PHY MDC, FPGA H1), PF0 = DATA0 (H2), PF1 = nCONFIG (H5) | same |
| GD32 owns PHY management: PB7 = MDIO (both PHYs), PB5 = PHYRSTB (both PHYs). FPGA has no MDIO pin | same |
| PA9/PA10 (USART0) also reach FPGA N3/L4 and Pico GP4/GP2 | same |
| Factory GD32 bootloader 0x08000000–0x08000BFF validates app packages and **copies the external package over the internal one after a software reset** | `analysis/MCU_resident_bootloader_analysis.json` |
| PHY2 (first RJ, U6) links 1000BASE-T full duplex; current image works with D08:11=0109, D08:15=0011 | `Preliminary_Telemetry_Report.md` §6 |

## 2. The throughput problem that drives the design

An 8-bit stream at 62.5 MHz carries at most **500 Mbit/s**. The goals in TEST-06 (≥900 Mbit/s UDP goodput, ≥850 Mbit/s TCP goodput) cannot be reached through the existing core datapath. The theoretical goodput ceilings at 1 Gbit/s, MTU 1500, without TCP timestamps, are:

| Traffic | Payload / wire bytes per frame | Ceiling |
|---|---|---|
| TCP, MSS 1460 | 1460 / (1460+20+20+14+4+8+12) = 1460/1538 | 949.3 Mbit/s |
| UDP `-l 1472` | 1472/1538 | 957.1 Mbit/s |
| UDP `-l 1400` (acceptance command) | 1400/1466 | 955.0 Mbit/s |

Three options were considered:

| Option | Consequence |
|---|---|
| A. Run the whole core at 125 MHz, 8-bit | Exactly line rate with no headroom. Previous work dropped the core to 62.5 MHz to close timing (`build_clk62.log`), so this is the highest timing risk and costs LE everywhere |
| B. Widen the whole core to 16-bit at 62.5 MHz | verilog-ethernet has no 16-bit variant of the IP/UDP layers; a full rewrite |
| **C. Fast path in the MAC clock domains (selected)** | Only the iperf3 *data* stream runs at 125 MHz × 8 bit, in small dedicated logic beside the MAC. Everything else stays at 62.5 MHz where timing already closes |

Option C is also the smallest. The iperf3 receiver discards payload and the sender may send any payload, so **the fast path needs no payload buffers**. A transmitted segment is regenerated from its sequence number when retransmission is needed (§5.3).

## 3. Block diagram

```text
                 125 MHz rx_clk (PHY2 RXC)           62.5 MHz core_clk                          GD32 (SPI ≤10.5 MHz)
 RGMII RX ─► IDDR ─► MAC RX ─► 64-byte delay line ─► classifier ─┬─► fast RX (iperf data sink, ACK info)
                                                                 └─► async FIFO 2 KiB ─► L2/L3/L4 slow path:
                                                                        ARP, IPv4, DHCP client, ICMP echo/ping,
                                                                        TCP engine (8 slots), stateless 503,
                                                                        UDP mailbox (NTP, iperf3 UDP connect) ◄─► SPI slave + register file ◄─► GD32
                                                                     ┌─◄ async FIFO 2 KiB ◄─ slow-path TX builder
 RGMII TX ◄─ ODDR ◄─ MAC TX ◄─ frame arbiter (slow path first) ◄─────┤
                 125 MHz gtx_clk                                     └─◄ fast TX (iperf data source, ACK generator)
```

* **Slow path (core_clk).** One frame at a time, 8-bit. It holds all control-plane state: DHCP, ARP, ICMP, TCP handshakes and HTTP/iperf3-control byte streams, UDP mailbox. Capacity is 500 Mbit/s, far above control-plane demand.
* **Fast path (rx_clk, gtx_clk).** It serves exactly one iperf3 data stream (`-P 1`, TEST-03) in one of four modes: TCP sink, TCP source, UDP sink, UDP source. It is armed by the GD32 after the iperf3 control exchange and disarmed at TEST_END, cancel, timeout or link loss.
* **GD32 (application).** HTTP server, iperf3 control protocol (JSON), SNTP client, PHY/MDIO setup, sensor sampling, configuration, journal in external Flash, FPGA loading at boot. It moves bytes through FPGA mailboxes; it never processes Ethernet/IP/TCP headers (ARC-02).
* **Pico/PC.** Not in the product path. Pico may be attached to USART0 as a service console (MON-04); absence changes nothing.

## 4. Slow path design

### 4.1 Single-port release profile (ARC-04, OPT-04)

Remove from the release profile: the second MAC/RX IDDR/FIFO, `packet_capture` (both instances), the A6/A7/A8/A9 capture SPI commands, the UDP echo on 8080, the alternating RX-port DHCP search and duplicated TX to PHY3. PHY3 TX pins are driven idle-low. The two-port build is an optional `` `define MRV308_PORT2`` profile and is reported separately.

### 4.2 Unified parser (ablation candidate)

The verilog-ethernet `udp_complete` instance contains separate AXI-Stream header pipelines for Ethernet→IP→UDP in both directions, the IP/UDP arbiters and an ARP module. The design keeps it as the **reference configuration R0**. It also defines a **compact configuration R1**: one RX parser that extracts Ethernet/ARP/IPv4/ICMP/UDP/TCP header fields into registers in a single pass, one TX frame builder that serialises a header template from registers, and one shared ones-complement checksum unit. Both are measured (§8). R1 is expected to save LE because the slow path never needs more than one frame in flight per direction. This is the largest uncertain saving and is the first thing to measure.

### 4.3 DHCP client (NET-01, NET-06)

Rewrite of `dhcp_endpoint.v`, delivered as `rtl/dhcp_client.v`:

* Option 12 Host Name = `MRV308_Rebuild` (14 bytes) in DISCOVER and REQUEST. Option 61 client-id = 01+MAC. Option 55 requests 1, 3, 6, 42 (NTP servers), 51, 54, 58, 59.
* States INIT → SELECTING → REQUESTING → BOUND → RENEWING (T1, unicast to server) → REBINDING (T2, broadcast) → INIT on expiry. T1/T2 come from options 58/59, or default to 0.5/0.875 of the lease.
* Retransmission with exponential backoff 4, 8, 16, 32, 64 s plus 0–1 s jitter from an LFSR. Lease-expiry handling unchanged in intent: the address is dropped at expiry.
* A link-down event (PHY status, provided by the GD32 through a register) returns the client to INIT-REBOOT (REQUEST for the previous address, then INIT). This covers cable reconnect and server loss.
* NAK → INIT. Optional static fallback (configuration register, set by GD32 from Flash config), taken after about 3 minutes without a lease while DHCP keeps retrying. While it is active, `addr_source=STATIC` is exposed so it cannot be confused with a lease.
* Exposes IP, mask, gateway, DNS (option 6, first), NTP server (option 42, first), server ID, lease, T1/T2 remaining, state, and counters.
* XID is derived from the MAC and a boot counter, not a constant, so two boards do not share it.

### 4.4 ICMP (TEST-01)

`rtl/icmp_engine.v`:

* Echo responder: Echo Request to the local IP → Echo Reply with the checksum adjusted incrementally (RFC 1624). Payload is buffered in 1 EBR, so payloads up to 1024 bytes are answered; larger requests are dropped and counted (`icmp_rx_oversize`). The Windows default is 32 bytes and Linux 56 bytes.
* Board-initiated ping: the GD32 writes target IP, identifier, size (≤1024), count, interval and timeout. The FPGA sends requests and timestamps request and reply with the free-running 1 µs counter; the GD32 reads per-sequence RTT. Min/mean/max/loss are computed in GD32 firmware.
* Rate limit: one in-flight reply and one in-flight request. A request that arrives while the reply buffer is busy is dropped and counted.

### 4.5 TCP engine: 8 slots

Implemented in `rtl/tcp_engine.v` (unsimulated). Per-slot state is about 272 bits. In the RTL it is held in 8-entry arrays that are only ever read and written through one "current slot" index, so they map to single-port distributed RAM rather than a 512-bit-wide EBR. Every operation is load → modify → store. Small fields the GD32 polls (state, flags, ring pointers) are duplicated in flip-flops. Segments are processed one at a time:

| Field | Bits | Note |
|---|---:|---|
| state | 4 | CLOSED, LISTEN-derived SYN_RCVD, SYN_SENT, ESTABLISHED, FIN_WAIT_1/2, CLOSE_WAIT, LAST_ACK, TIME_WAIT (short), FASTPATH |
| class | 2 | HTTP, IPERF_CTRL, IPERF_DATA, CLIENT (board-initiated) |
| peer IP / peer port / local port | 64 | lookup key |
| rcv_nxt, snd_una, snd_nxt | 96 | |
| peer window, peer wscale, peer MSS | 36 | |
| RTO timer, retry count, idle timer | 32 | 1 ms tick |
| TX ring read/write pointers | 22 | 1 KiB per slot |
| RX ring read/write pointers | 20 | 512 B per slot |

* Lookup is a sequential search over 8 rows, at most 8 cycles. That is cheaper than a CAM, and even a 64-byte frame takes 64 cycles to arrive.
* **Slot reservation (WEB-03):** slots 0–5 HTTP (five browsers + one reconnect or extra asset connection), slot 6 iperf3 control, slot 7 iperf3 data. HTTP never takes 6–7 and iperf3 never takes 0–5, so a browser storm cannot block a benchmark and a benchmark cannot block browsers. The ablation reports 7 slots (the WEB-03 minimum) as an alternative.
* **Sixth client (WEB-04):** a SYN to port 80 with no free HTTP slot is handled by a *stateless busy responder*. It sends a SYN-ACK whose ISN encodes a hash of the 4-tuple (SYN-cookie style). On the first data segment it sends one segment from ROM, `HTTP/1.1 503 Service Unavailable`, `Retry-After: 2`, `Connection: close`, a short HTML body, then FIN. It keeps no per-connection state and no retransmission. If the segment is lost, the browser retries. A RST is never sent to a browser for capacity reasons.
* **Bounds (NET-04, WEB-06):** idle timeout 5 s for a connection with no request yet, 30 s keep-alive idle; RTO 200 ms initial, doubling, 6 retries then abort; TIME_WAIT shortened to 2 s (the board never reuses a 4-tuple quickly as a server). RX ring 512 B: the advertised window is the free space, so a slow GD32 slows the peer instead of dropping data. Request size is limited by the GD32 (4 KiB header limit → 431).
* TX ring 1 KiB per slot with retransmission from the ring. HTTP throughput per connection is about 1 KiB per RTT, roughly 8 Mbit/s on a LAN. That is ample for a ~10 KB page and 1 Hz telemetry.
* MSS advertised by slow-path slots: 536. Slow-path frames therefore stay ≤ 590 bytes, which lets the slow-path RX FIFO hold several frames.
* Options parsed: MSS, window scale. SACK, timestamps and other options are ignored (not echoed).

### 4.6 UDP mailbox

Two GD32-registered local UDP ports (NTP client port, iperf3 5201). Matching datagrams up to 512 B go to a 1 KiB RX mailbox with a 4-tuple header. The GD32 can send datagrams through a 1 KiB TX mailbox. Overflow drops the datagram and counts it.

## 5. Fast path design (TEST-02/03/06)

Implemented in `rtl/fast_path.v` (unsimulated). Integration consequence: the top level can no longer use `eth_mac_1g_fifo` as one block. It instantiates `eth_mac_1g` and two `axis_async_fifo`s separately, and inserts `fast_path` between the MAC RX output and the RX FIFO (rx_clk) and between the TX FIFO output and the MAC TX input (gtx_clk). The TX FIFO must run in frame mode, so a slow-path frame is offered only when complete. The MAC must keep padding enabled (fast ACK frames are 54 bytes).

### 5.1 Arming

After the iperf3 parameter exchange the GD32 writes the fast-path descriptor: mode, peer IP/MAC (from the ARP cache), ports, initial sequence numbers taken from slot 7, MSS, peer window scale, UDP block length, UDP target bitrate, duration bound, and 64-bit counter format. It then issues FP_HANDOFF to the TCP engine (slot 7 enters FASTPATH and the slow path ignores its segments) and sets `ENABLE`. After STOP, the GD32 reads the fast path's final `SND_MAX`/`RCV_NXT` and passes them to the TCP engine with FP_RESUME. The slow path can then complete the FIN exchange. The exact sequence is in docs/03 §2.8.

### 5.2 RX side (rx_clk)

* A 64-byte delay line (distributed RAM, 10 bits wide) lets the classifier decide before the frame reaches the slow-path FIFO. Frames matching the armed 4-tuple never enter the FIFO; all other frames pass unchanged. This keeps line-rate data out of the 500 Mbit/s slow path.
* **TCP sink:** verifies the IPv4 header checksum and the TCP checksum (running 16-bit sum) and the sequence. If `seq == rcv_nxt` and the checksum is good, it advances `rcv_nxt` and adds the payload bytes. Otherwise it drops the segment and raises an immediate duplicate-ACK request. The ACK policy is one ACK per two full segments or 100 µs. The advertised window is a fixed 4 MiB using wscale 7 (data is consumed instantly).
* **UDP sink:** counts packets and bytes and reads the iperf3 header (`sec`, `usec`, 32/64-bit `pcount`). It computes lost and out-of-order counts like iperf3 (`pcount` gaps and decreases) and the RFC 1889 jitter estimate `J += (|D| − J)/16` in 1/65536 µs fixed point, using the 1 µs free-running counter as the arrival clock.
* **TCP source support:** reads ACKs for the armed 4-tuple: `snd_una`, peer window, duplicate-ACK count.
* Values cross to the gtx_clk domain through a toggle-handshake register bundle (no multi-bit Gray paths).

### 5.3 TX side (gtx_clk)

* **Frame arbiter.** At a frame boundary a slow-path frame always wins; the fast generator sends only when the slow-path TX FIFO holds no complete frame. With slow-path frames ≤ 590 bytes, a control frame (DHCP renewal, ARP, ping reply, HTTP segment) waits at most one fast frame, about 12.3 µs (TEST-07).
* **TCP source.** It emits MSS-sized segments while `snd_nxt − snd_una < min(peer_window, WIN_CAP)` (WIN_CAP is a register, default 256 KiB). The payload is all-zero, so the TCP checksum covers only header fields and is computed in 3 pipelined adds before the frame starts. Retransmission is go-back-N from `snd_una`, triggered by 3 duplicate ACKs or by RTO (min 20 ms, doubling, cap 1 s). Because payload = f(nothing), no retransmission buffer is needed. Retransmitted segments are counted (iperf3 `retransmits`, `sender_has_retransmits=1`).
* **UDP source.** It emits `-l`-byte datagrams with iperf3 header (`sec`/`usec` from board wall time if synchronised, else monotonic — flagged in the journal; `pcount` 32 or 64-bit), zero payload, UDP checksum 0 (legal for IPv4). The rate is set by a token bucket in bytes/µs from the requested `-b`.
* **ACK generator** for the TCP sink, fed by the RX side.

### 5.4 Limits, stated honestly

* Congestion control on the TCP source is a fixed window cap with go-back-N. That is adequate on a dedicated LAN but is not Reno/CUBIC. The journal records it, and on a shared or congested network the achieved figures and retransmissions are reported, not hidden.
* One stream. `-P >1` and `--bidir` are refused by the GD32 control code with `SERVER_ERROR` and a message (TEST-03 makes them optional profiles).
* Out-of-order TCP segments are not reassembled (they are dropped and duplicate-ACKed). On a direct LAN path this costs nothing; on reordering paths it costs throughput, and the retransmission counts on the PC show it.

## 6. GD32 ↔ FPGA link

* SPI mode 3 with PA4 as chip select. When CS is high, FPGA MISO is high-impedance, because the bus is shared with the external Flash. The current DHCP image drives MISO without CS and **must not be used while the GD32 accesses Flash**.
* As implemented (`rtl/spi_regs_slave.v`), the slave front end samples SCK/MOSI/CS in the 62.5 MHz core domain through 2-flop synchronisers and changes MISO right after each rising SCK edge. That avoids a clock crossing into the register file and needs SCK ≤ 10.5 MHz with high/low times ≥ 40 ns. The GD32 uses PCLK/8 = **10.5 MHz** at an 84 MHz PCLK2 (to be confirmed against the clock tree the firmware actually configures); PCLK/16 is the fallback if the margin proves too small. The factory 24 MHz is *not* supported.
* No interrupt line: L4/N3 are shared with USART0 and the Pico. The GD32 polls a 1-byte event register at ≥1 kHz (5-byte transaction ≈ 4 µs).
* Command framing and the register map are in `03_Interfaces_Registers_API.md`.

## 7. Clocks and timing (OPT-05)

| Clock | Source | Freq | Domains |
|---|---|---|---|
| clk25 | U6 CLKOUT → E1 | 25 MHz | PLL input only |
| gtx_clk | PLL | 125 MHz | MAC TX, fast TX, SPI front end |
| core_clk | gtx/2 (existing divider + DCC) | 62.5 MHz | slow path |
| rx_clk | PHY2 RXC → M1 | 125 MHz | MAC RX, fast RX |

The final SDC must contain `set_input_delay` for RXD/RX_CTL relative to rx_clk for the selected PHY RX delay, `set_output_delay` for TXD/TX_CTL relative to the forwarded TXC, and `set_clock_groups -asynchronous` (or false paths that HqFPGA accepts) between rx_clk, gtx_clk and core_clk except through the synchronisers. Earlier work found that HqFPGA crashed on generated-clock chains (`timing_generated_crash.sdc`); explicit root clocks remain the workaround. Positive internal-only slack is **not** acceptance (OPT-05).

## 8. Resource budget

### 8.1 Estimates (unmeasured, for planning only)

| Block | LE estimate | EBR estimate | Basis |
|---|---:|---:|---|
| Single MAC + RGMII + 2 KiB RX/TX async FIFOs | 1300–1700 | 4–6 | part of measured 7478; FIFOs deepened from 1 KiB so 1518-byte frames are not oversize-dropped |
| R0 verilog-ethernet ARP/IPv4/UDP | 3000–4000 | 0–1 | part of measured 7478 |
| R1 unified parser/builder (alternative to R0) | 1500–2200 | 0–1 | to be measured |
| DHCP client with renew/rebind/hostname | 700–1000 | 0 | existing endpoint plus new states |
| ICMP echo + ping | 300–450 | 1 | |
| TCP engine, 8 slots + busy responder | 1800–2600 | 13 (1 state + 8 TX + 4 RX) | |
| UDP mailbox | 200–300 | 2 | |
| Fast path RX + TX + CDC | 1500–2100 | 0 | no payload buffers |
| SPI slave, registers, counters, snapshot | 600–900 | 0–1 | **likely underestimated**: the implemented read decoder (`mrv308_rebuild_top.v`) is a ~150-word × 32-bit mux plus 35 writable words (1120 FFs). If it is large in the ablation, move status words into an EBR mirror refreshed round-robin |
| **Total with R0** | **9400–13050** | **20–24** | 78–108 % of LE |
| **Total with R1** | **7900–11250** | **20–24** | 66–94 % of LE |

The upper bound with R0 exceeds the device. **The R0/R1 measurement is therefore the first DEL-02 task.** If R1 also fails to fit with timing margin, the decision order (OPT-06) is:

1. Reduce counter widths where §8.3 allows and share the ICMP buffer with the UDP mailbox.
2. 7 TCP slots (WEB-03 minimum: 5 browsers + iperf3 control + data), with the busy responder for any more.
3. Move ACK generation for the TCP sink into the slow path (cuts fast-path LE; the ACK rate halves, which lowers the TCP forward ceiling — measure it).
4. Only then propose a scope change to the user, with the measured numbers.

### 8.2 OPT-03 ablation matrix (to be filled on the lab machine)

Same HqFPGA version, device `SL2-12E-8F256C`, same SDC, same seed, same top-level I/O. Each row reports LE, registers, EBR, distributed RAM, PLL, Fmax per clock, WNS/TNS setup and hold, and pass/fail of the acceptance subset that row claims.

| ID | Ports | Profile | Parser | Slots | RX/TX FIFO | Fast path | Purpose |
|---|---|---|---|---|---|---|---|
| A0 | 2 | diagnostic | R0 | — | 1 KiB | no | reproduce 7968/9 baseline |
| A1 | 2 | release | R0 | — | 1 KiB | no | reproduce 7478/7 baseline |
| A2 | 1 | release | R0 | — | 1 KiB | no | cost of 2nd port |
| A3 | 1 | release | R0 | — | 2 KiB | no | FIFO depth cost |
| A4 | 1 | release | R1 | — | 2 KiB | no | parser alternative |
| A5 | 1 | release | best of A3/A4 | 8 | 2 KiB | no | TCP engine cost |
| A6 | 1 | release | 〃 | 7 | 2 KiB | no | slot count |
| A7 | 1 | release | 〃 | 8 | 2 KiB | yes | full release |
| A8 | 1 | release | 〃 | 8 | 4 KiB | yes | FIFO depth sensitivity |
| A9 | 1 | release | 〃 | 8 | 2 KiB | yes, ACKs in slow path | fallback 3 |
| A10 | 2 | release | 〃 | 8 | 2 KiB | yes | optional two-port profile |
| A11 | 1 | diagnostic | 〃 | 8 | 2 KiB | yes + capture | debug profile |

"HTTP application placement" (OPT-03) is fixed by ARC-02. TCP is in the FPGA and HTTP content is in the GD32. The only alternative is an FPGA ROM serving the static page, which removes about 10 KB of SPI traffic per page load but costs ~10 EBR. It is row A12 if EBR is spare after A7.

### 8.3 Counter widths (OPT-04)

The GD32 polls counters every 1 s (telemetry period) and keeps 64-bit canonical totals (MON-05). The FPGA counters therefore only need to avoid two wraps between polls:

| Counter | Max rate | FPGA width | Wrap time | Note |
|---|---|---:|---|---|
| RX/TX bytes | 125 MB/s | 32 | 34 s | ≥ 30× poll period |
| RX/TX frames | 1.49 M/s | 24 | 11 s | |
| Error/drop counters | ≤ 1.49 M/s | 24 | 11 s | |
| Fast-path payload bytes | 125 MB/s | 40 | 2.4 h | also read once at job end for iperf3 results, independent of polling |
| Uptime | 1 µs | 48 | 8.9 years | monotonic time base for the whole product |

The GD32 detects a missed poll window (delta time > 10 s) and marks the 64-bit totals with `discontinuity=true` instead of guessing.

### 8.4 Measured 2026-12-04 (HqFPGA 3.0.5, SL2-12E-8F256C, `run_build.ps1 -Stop pack`)

Every row uses the same tool, SDC, pin file and top-level I/O, with `rtl.set -infer_rom off`. LE is the packer's "Logic Element (LE) Utilization" (2 LE per SLICE). Ablation tops replace a block by straight wires (fast path) or by a stub with constant outputs (engines). Build folders are `build/out/20261204_*`.

| Row | Content | LE | SLICE (LOGIC / CCU2 / RAMD) | EBR |
|---|---|---:|---|---:|
| audit | release top, `-infer_rom off -ram_infer_min_size 1024` (2026-12-04 audit setting) | 32379 | 16242 (11692 / 4502 / 48) | 24 |
| A7 | release top: TCP slot state as distributed RAM, `wc16`/`replied` rewritten | **29708** | 14861 (9981 / 4502 / 378) | 24 |
| A7−FP | A7 without fast path | 23793 | 11899 (8580 / 2977 / 342) | 24 |
| A7−FP−TCP | … and TCP engine stubbed | 13822 | 6931 (5400 / 1423 / 108) | 12 |
| base | … and ICMP, DHCP, mailbox stubbed: MAC, 2 KiB FIFOs, verilog-ethernet ARP/IPv4/UDP, SPI, registers, read mux | 8521 | 4374 (3893 / 457 / 24) | 6 |

Cost of each block, by difference (interactions included), against the §8.1 estimate:

| Block | Measured LE | §8.1 estimate |
|---|---:|---:|
| Fast path | 5915 | 1500–2100 |
| TCP engine (8 slots, busy responder) | 9971 | 1800–2600 |
| ICMP + DHCP + UDP mailbox | 5301 | 1200–1750 |
| Base (MAC, FIFOs, R0 stack, SPI, registers) | 8521, a lower bound: stubbed engines also remove register-file logic | 4900–6600 |
| **Total** | **29708 = 247 %** | 9400–13050 |

Where the area goes (standalone synthesis of each module, cell counts):

| Module | FF | LUT4 | CCU2 (carry, 1 SLICE each) | RAM16 | EBR |
|---|---:|---:|---:|---:|---:|
| tcp_engine | 2507 | 5591 | 1570 | 78 | 12 |
| fast_path | 3951 | 2335 | 1525 | 12 | 0 |
| dhcp_client | 1311 | 1960 | 362 | 0 | 0 |
| icmp_engine | 679 | 782 | 415 | 16 | 4 |
| udp_mailbox | 229 | 123 | 82 | 0 | 2 |
| spi_regs_slave | 146 | 123 | 24 | 0 | 0 |

Carry chains alone are 4502 SLICEs (9004 LE, 30 %). They come from the many 32-bit sequence-number adders and comparators that the engines evaluate in parallel within one cycle (`tcp_engine` E_P1/E_TB2, the fast path's TCP source/sink), and from counters. The device has 48 EBR (9 Kbit each); 24 are free.

**Conclusion (OPT-06).** The §8.1 fallback steps cannot close a 17.7k LE gap: counter widths, 7 slots and ACKs in the slow path are each worth a few hundred LE. Even removing both the fast path and the TCP engine leaves 13822 LE. Fitting the device needs an architecture change in how the engines are built, decided by the user before any requirement is reduced:

1. **Sequential engines, all features kept.**
   * TCP: one shared 32-bit ALU and slot state in EBR, several cycles per segment. There is time for this: at 62.5 MHz a minimum frame leaves ≥ 40 cycles.
   * One shared RX parser/checksum for ARP/IPv4/UDP/ICMP/TCP (R1, row A4), replacing verilog-ethernet `ip_complete`/`udp_complete`.
   * Counters and status in an EBR counter bank and mirror.
   * Fast path: share the parser and keep one status copy instead of per-domain duplicates.
   * Rough target 10–12k LE, unproven. This is a rewrite of `tcp_engine`, `fast_path` and the stack glue, with every bench re-run.
2. **Soft CPU for the slow path.** A small RV32 core (≈1.5–2.5k LE) with code and buffers in the 24 free EBR (27 KB) would replace the TCP/ICMP/DHCP/mailbox RTL (≈15.3k LE measured). That moves protocol work into firmware, which ARC-02 currently places in FPGA RTL. The fast path stays in RTL.
3. **Scope change.** Drop the line-rate fast path: TEST-06's ≥ 850/900 Mbit/s goals become unreachable and the slow path caps below 500 Mbit/s. This alone does not fit (23793 LE), so it only helps in combination with 1 or 2.

### 8.5 Decision 2026-12-04: option 2, a soft CPU for the slow path

The user chose option 2. The slow-path protocol engines become firmware on a small RV32I core inside the FPGA. The line-rate fast path stays in RTL. Sections 4.2–4.6 (RTL parser, DHCP, ICMP, TCP engine, mailbox) and the slow-path rows of §8.1 are superseded by this section. They stay in the tree as the reference behaviour the firmware must match, and their testbenches remain the behavioural specification.

**ARC-02 reading.** The network stack still runs inside the FPGA, on the soft CPU, never on the GD32, PC or Pico. What changes is that it runs on a processor built from the FPGA's logic instead of in dedicated state machines. The GD32's role is unchanged: HTTP content, sensors, configuration, boot and logging. Record this interpretation in the acceptance report.

**Block plan** (core_clk 62.5 MHz unless noted):

| Block | Kept / new | Role |
|---|---|---|
| PLL, RGMII, `eth_mac_1g`, `fast_path`, 2 KiB MAC↔core async FIFOs | kept | unchanged; the fast path still diverts the armed iperf3 4-tuple |
| `rtl/rv32_core.v` | new | own multi-cycle RV32I: register file in one EBR, one 32-bit adder shared by ALU, compare and address, 4-bit/1-bit serial shifter, no interrupts, no CSRs; ECALL/EBREAK/illegal stop the core (`trap`) |
| Code + data RAM | new | EBR, word-wide, byte strobes; code is initialised in the bitstream (EBR init verified, §8.6). A GD32 SPI loader is optional, only for firmware updates without a new bitstream |
| RX/TX frame DMA | new | copies frames between the async FIFOs and EBR frame buffers. Each accumulates the Internet checksum (RFC 1071) over the frame from a programmable offset, so the CPU never sums payload bytes |
| Timer | new | the existing 48-bit µs uptime and 1 ms tick, readable by the CPU |
| GD32 window | new, replaces the 150-word read mux | a dual-port EBR region at the SPI addresses of docs/03, so the GD32's register, TCP-ring and mailbox accesses keep their addresses. The CPU firmware keeps the status words and the rings in it |
| `udp_complete`, `eth_axis_rx/tx`, stream glue, `dhcp_client`, `icmp_engine`, `tcp_engine`, `udp_mailbox` | removed from the release top | replaced by firmware |

**EBR budget (48 blocks of 9 Kbit, 1 KiB of data each):**
* MAC FIFOs: 4–6.
* Register file: 2 (measured, §8.6).
* RX frames: 4 (2 × 2 KiB).
* TX frames: 2.
* TCP rings: 8 slots × (512 B TX + 512 B RX) = 8.
* GD32 window and status: 1–2.
* Code + data + stack: up to 24, which bounds the firmware at about 20 KiB code + 4 KiB data.

That totals 44–47 of 48. The TX ring halves from 1 KiB to 512 B per slot to fit; the HTTP sender already works in ≤ 512 B pieces.

**LE budget, to be measured:**
* Base without the verilog-ethernet stack.
* Core ≈ 1–1.5k.
* DMA + checksum + window ≈ 1k.
* Fast path 5.9k as measured.

The fast path then dominates: expect ≈ 11–12.5k, so its status duplication and parser also need the reductions listed under option 1. Measure before more RTL is written.

**Firmware toolchain.** The core runs RV32I code, built with xPack `riscv-none-elf-gcc` 15.2.0-1 (unpacked 2026-12-04; see §8.6).

### 8.6 Soft-CPU measurements

Measured 2026-12-04 with HqFPGA 3.0.5 and `-infer_rom off`. LE are pack counts.

| Item | Result |
|---|---|
| `rtl/rv32_core.v` alone | 894 LE (FF 208, LUT4 798, CCU2 48), 2 EBR. The register file is inferred as a 32×32 dual-port RAM, which takes 2 EBR rather than the 1 budgeted above |
| Core + 16 KiB RAM (4 byte lanes of 4096 × 8, synchronous read, `$readmemh` init) | 1034 LE, 18 EBR (2 + 16) |
| Cycles per instruction | About 3.8 with zero-wait memory. Each instruction takes fetch, register read A and execute; loads and stores add the memory cycle, and shifts take 1 cycle per 4 bits plus the remainder.<br>With synchronous-read EBR, every access has one wait state. Compiled C (the smoke test below) measured **6.56 CPI**: 27911 instructions in 183001 cycles. At 62.5 MHz that is about 9.5 MIPS. This is enough for ARP, ICMP, DHCP and HTTP-rate TCP; line-rate traffic stays in the fast path. If more speed is needed, the fetch address can be presented one cycle early (the next PC is known in S_EXEC), which removes the fetch wait state |
| Firmware toolchain | xPack GNU RISC-V Embedded GCC 15.2.0-1 in `..\tools\xpack-riscv-none-elf-gcc-15.2.0-1\bin`, with an `rv32i/ilp32` multilib (`-march=rv32i -mabi=ilp32`, libgcc for multiply and divide). **Smoke test 2026-12-04:** a C program ran on `rv32_core` in Icarus with byte-strobed 16 KiB memory. It covers CRC-32, the RFC 1071 checksum over an odd length, 32/64-bit multiply and divide through libgcc, signed `/ % >>`, and `.data`/`.bss` start-up. All 11 results equal the same source built for the PC, and the run stopped on the final `ebreak` |
| Functional test (`tb/run_rv32_core.ps1`) | PASS, 24306 checks. A directed known-answer program, a CSR/ECALL trap program, and 24 random programs of 1400 instructions checked in lockstep against a reference model, with and without random wait states. Three injected bugs (SLTU, SH strobes, SRA fill) were each caught |
| EBR initialisation from `$readmemh` | **supported**. Two builds whose RAM init differed in two bytes gave different bitstreams (59350 B vs 60518 B), and rebuilding the first one unchanged was byte-identical. So the code can live in the bitstream, and the GD32 SPI loader is not needed for boot. It remains an option for updating the firmware without rebuilding the bitstream |

**Still to measure:**
* The base LE of the release top without the verilog-ethernet stack.
* The DMA, checksum and window blocks.
* The fast path after its reductions.

### 8.7 Soft-CPU subsystem as built (2026-12-05)

Status: written, simulated, synthesized and packed (measurements below). **Not placed, routed or run on hardware.** Files:
* `rtl/mrv_soc.v`: CPU, code RAM, frame buffers, GD32 window, command queue.
* `rtl/mrv308_rebuild_top.v`: the new release top. The engine top is kept for reference as `rtl/ref/mrv308_rebuild_top_engines.v`.
* `fpga_fw/`: the firmware.
* `fpga_fw/soc.h`: the authoritative CPU memory map; this section only summarises it.

**Differences from the §8.5 plan:**
* There is no separate DMA engine. The RX writer stores each frame into a 4 KiB ring in rx_clk and adds a header word `{length, RFC 1071 sum from byte 14}`, so the firmware never sums payload bytes. The TX reader streams one of two 2 KiB buffers in tx_clk. These replace the two 2 KiB async FIFOs.
* The code RAM is **24 KiB**, as two power-of-two banks: A = 4096 words (16 KiB) and B = 2^`RAM_B_AW` = 2048 words (8 KiB). The firmware is 17.8 KiB of code (`-Os -msave-restore`), plus 1.4 KiB of `.bss` and a 1 KiB stack (the deepest path measured with `-fstack-usage` is about 0.6 KiB). 16 KiB did not fit.
* The RAM is banked because HqFPGA rounds a non-power-of-two depth up. Measured 2026-12-05 on a core + RAM probe: 5120 and 6144 words both took 34 EBR (2 + 4 × 8), the same as 8192.

**CPU memory map** (byte addresses):

| Base | Region |
|---|---|
| 0x0000_0000 | Code and data RAM, 24 KiB, initialised from the bitstream |
| 0x1000_0000 | GD32 window, SPI 0x0000–0x07FF. Words read big-endian as on SPI, so SPI byte `a` is CPU byte `a ^ 3`. The GD32 can write only the configuration bytes listed in `win_writable`; all other bytes belong to the firmware |
| 0x2000_0000 | TCP rings, 8 slots × 1 KiB: RX at +0, TX at +0x200 (SPI 0x1000 + 0x100·n) |
| 0x2000_2000 | UDP mailbox, 1 KiB: RX at +0, TX at +0x200 (SPI 0x1800) |
| 0x3000_0000 | RX frame ring, 4 KiB, read only |
| 0x3000_1000 | TX buffers, 2 × 2 KiB, write only |
| 0x4000_0000 | MMIO: RX_HEAD/TAIL, TX send/busy, µs counter, command queue, CMD_DONE, events, LOCAL_IP, FP_SEEN, mailbox pointers, NET_CTRL, FP_PEER_IP, restart count; per-slot ring pointers at +0x100 |

**GD32-visible behaviour is unchanged** (docs/03 addresses). Strobe writes (TX_COMMIT, TCP CMD, mailbox RX_DONE and TX_GO, ping GO/STOP/RES_POP, NET_CTRL) go into a 16-entry command queue that the firmware drains. A GD32 read right after a command must not show stale status. So the hardware holds "pending" bits that mask the affected fields at once: CMD_BUSY, RX_FULL, TX_BUSY, ping BUSY and the result count. The bits clear when the firmware writes CMD_DONE with the queue empty. Ring pointers that the GD32 moves are hardware counters, merged into the slot status words on read: RX_AVAIL, TX_FREE, and the mailbox TX length. A CPU trap holds the core in reset for 15 cycles and restarts it. The firmware keeps the GD32's configuration across a restart, and SPI word 0x002C reports the restart count.

**Verification (2026-12-05):**

| Check | Result |
|---|---|
| Firmware host tests (`fpga_fw/test/run_host_tests.ps1`) | PASS, 139 checks. The firmware is built with `-DHOST` against a C model of `mrv_soc`, with an independent peer that builds and checks frames. **Covers:** ARP; ICMP echo, including padded odd and even lengths, a bad checksum, 1024 and 1025 bytes; UDP no-port and bad checksum; FP_SEEN; 300 frames through a wrapping ring and 30 queued back-to-back; the DHCP cycle with renew via ARP, rebind, expiry, NAK and a 192 s static fallback with backoff; the TCP HTTP lifecycle across the ring end with RTO and RST; the busy 503 page and RST to a closed port; half-open slots freed; iperf3 slots with WS 7, SELECT, FP_HANDOFF and FP_RESUME; active open and ABORT; the ping client with duplicate and loss; the mailbox both ways; NET_CTRL off and on. **Defects found and fixed:** DHCP did not restart its timer when the network was re-enabled (first DISCOVER delayed); DHCP state reached the window up to 1 s late; idle half-open TCP slots raised flags the GD32 had to clear |
| RTL bench (`tb/run_mrv_soc.ps1`) | PASS, 39 checks. `mrv_soc` with the real firmware image on `rv32_core` in Icarus, with separate rx/tx clocks. **Covers:** boot defaults in the window; static configuration over SPI; ARP and ICMP replies with checksums recomputed; mailbox RX through the ring, SPI pops and the RX_DONE pending mask; TCP open, SPI pops and pushes, the RX_AVAIL and TX_FREE overrides, TX_COMMIT, CLOSE with CMD_BUSY pending and FIN; no CPU restart. **Defects found and fixed:** an empty command-queue read returned uninitialised queue data (X in simulation, so the firmware spun); TX_FREE was enabled after ESTABLISHED was published |

**Build measurements (2026-12-05, HqFPGA 3.0.5, `build/run_build.ps1 -Stop pack`, pack counts):**

| Build | LE | EBR | Notes |
|---|---:|---:|---|
| Release top, code RAM as one 6144-deep array | 12759 | 53 | the code RAM was rounded up to 32 EBR |
| **Release top, banked code RAM** (`out/20261204_213713_softcpu_banked`) | **12726 / 12032 (105.8 %)** | **45 / 48** | 44 true-dual-port + 1 single-port blocks; 15 RAM16X4D (fast-path delay line, command queue). Timing-driven mapping slack −1.19 ns; not placed or routed |
| Ablation: fast path replaced by a pass-through stub | 7330 | 45 | fast path ≈ 5400 LE, including its status and configuration registers in the top |
| Ablation: `mrv_soc` replaced by a stub | 10570 | — | soft-CPU subsystem ≈ 2150 LE, of which the core is ≈ 900 |

The soft CPU took the design from 29708 LE (the engine top) to 12726 LE. EBR fits with 3 spare. **LE is still 694 over (5.8 %).** Splitting the total:
* fast path ≈ 5.4k;
* soft-CPU subsystem ≈ 2.15k;
* the rest ≈ 5.15k: MAC, SPI slave, the top's hardware registers, MAC counters with their clock-domain copies, and the hardware read mux.

**LE reduction, 2026-12-05 (pack counts, same tool and flow):**

| Build | LE (packed) | Natural LE before the packer's 98 % squeeze | EBR |
|---|---:|---:|---:|
| `softcpu_banked` (start) | 12726 | — | 45 |
| `lecut1` | 12220 | — | 45 |
| `lecut2` | 12121 | — | 45 |
| `lecut3` | 11842 | 13406 | 45 |
| **`lecut4`** (current sources) | **11828 / 12032 (98.3 %)** | 13128 | **45 / 48** |

The packer reports "Area ratio limited: 98%". It squeezes the natural count towards 98 % of the device, so the packed figure floors near 11.8k whatever the cuts. The natural count is the honest measure of headroom, and it is still about 1.1k LE above the device. Place-and-route will show whether the squeezed packing can be routed.

Cuts made, all in `rtl/fast_path.v` unless noted. Behaviour is unchanged: `tb/run_fast_path.ps1` passes 345 checks, and it gained odd-length 1401-byte datagrams.
* **RX checksums:** both use one 17-bit deferred end-around-carry accumulator each, fed a byte at a time. There is no 16-bit word assembly and no second adder, and the final check is a constant compare (`csum_ok`).
* **TX checksums:** the IP and L4 checksums are summed by one sequencer that walks 14 header words, one per cycle. It replaces two parallel adder trees.
* **TCP header length:** one subtractor gives both the TCP payload length and the header-length check.
* **Sequence check:** the packet-counter comparison is one 33-bit subtraction.
* **Jitter path:** narrowed to 24/20 bits; the clamp is the same.
* **TX timers:** ACK delay, progress and drain are 21-bit saturating age counters ticked every µs. Before, each kept a 32-bit timestamp and a 32-bit subtractor.
* **Rate path:** the µs counter is 20 bits and the rate credit 30 bits.
* **Retransmit:** `rexmit` is `snd_nxt != snd_max`, relying on the invariant snd_una ≤ snd_nxt ≤ snd_max, instead of a magnitude compare.
* **Configuration words (`rtl/mrv308_rebuild_top.v`):** fast-path configuration words 0x0804–0x0837 are write-only and read as 0, so they need no read mux. docs/03 §2.8 records this.

Tried and dropped: moving the 64×10 delay line to EBR. HqFPGA kept it in RAM16X4D (EBR stayed at 45), so the asynchronous read was restored.

**Place-and-route of `lecut3`** (`out/20261204_223043_lecut3_route`, `-effort high` place, `-effort extra` route):
* Placement completes in 159 s. Final placement WNS is −6.28 ns, and the router's pre-route estimate of worst slack is −5.01 ns.
* Routing had not converged after about 13 h. Round 1 left 8420 sinks unrouted (20018 with conflicts), and the unrouted count keeps rising through round 2. This is the congestion expected at 98 % fill.
* **Not yet shown:** that the design routes, and that it meets 62.5/125 MHz. Do not treat the pack result as fitting.

**Audit 07 (2026-12-05), independent run of the same 11828/12032 LE design:**
* Placement WNS −7.877 ns.
* A `-effort low` route had not converged after 900 s.
* The audit's diagnostic variant, with the fast path replaced by a pass-through stub, routed at 6865 LE / 45 EBR. On the board it showed the EBR loading problem (§8.6, docs/05 C5/D3).

It also found:
* `run_build.ps1` marked `completed` even for SEVERELY FAILED timing, and the slot tool accepted it. There is now a timing gate: `timing_accepted` in `build_record.json`, required by `make_fpga_slot.py` unless `--diagnostic`.
* The diagnostic SDC left sys125 at −0.483 ns setup and rx0 at −2.198/−0.619 ns setup/hold.

Routing closure (finding 1) is still the release blocker. The candidates below are its work list.

**LE cuts #4–#5 and timing pipelining (2026-12-05, "cut LE and re-route").** The packer's 98 % squeeze makes "natural LE" (the count before squeezing) the measure that matters. Diagnostic routes showed where the routable limit lies: `route_nostat_nomac` (10447 LE, 86 %) routed completely in about 3 h, while `route_nostat` (11012 LE, 91 %) still had about 2700 unrouted sinks in its second round when it was stopped. That diagnostic routed, but its timing was far off: sys125 setup −7.08 ns, rx0 setup −5.81 ns, hold −0.62 ns. Two pieces of work therefore had to go together: cut the release top below about 10.5k LE, and shorten the long single-cycle paths.

| Build | Natural LE | Notes |
|---|---:|---|
| `lecut8` | 10651 | mailbox, RX parser and counter cuts |
| `lecut9` | 10646 | TX section rebuilt with registered decision terms (timing); LE flat |
| `lecut10` / `route_lecut10b` | **10493 → 10484 / 12032 (87 %)** | two-stage RX end of frame, jitter sequencer, `rv32_core` register sharing, FP_MODE readback trimmed |

What changed. All benches still pass: `tb_fast_path` 362 checks, `tb_rv32_core` 24306, `tb_mrv_soc` 39.
* **RX header check:** one running comparator (`p_match`) checks each expected header byte (MAC, EtherType/IP version, both IPs, both ports) as it arrives. This replaces wide compares at the end of the frame. `l4_end` is registered at byte 18.
* **RX end of frame:** stage 1 registers the checks (`e_*`, including the payload length and the UDP-loss gap). Stage 2, one cycle later, acts on them. `e_plen` also feeds the RX statistics bank.
* **Jitter:** a 4-state sequencer computes D, the 1 s wrap correction, |D| − J and J += …/16, one step per cycle. It replaces one combinational chain.
* **RX → TX mailbox:** 116 → 76 bits. The 32- and 8-bit fields carry only the armed mode's values (sink: rcv_nxt / ack_req; source: last_ack / ack_seen).
* **TX decisions:** every decision term is a register, updated each cycle: send window, in-flight, retransmit, RTO, ACK due, duplicate-ACK, rate credit, stop. After each state change (arm, frame start, RTO, fast retransmit), a 4-cycle hold (`w_hold`) lets the registered terms settle. Mailbox-derived terms also wait until the sample is 3 cycles old. Decisions are delayed by a few tx_clk cycles at most, never made on stale data. The send-window scaling, the IP/L4 length fields and the payload amount are no longer stored separately.
* **TX output register:** the generated byte stream goes through `o_d/o_v/o_l` before the MAC, so the header/payload byte mux no longer drives the MAC CRC in the same cycle.
* **`rv32_core`:** load/store address and store data use `op_a`/`st_data` instead of separate registers, and shifts run in `op_a`. This saved only about 5 LE, because those flip-flops had been paired with LUTs.
* **Tried without effect:** packer `-effort high` and `-area`.

**Timing closure, second round (2026-12-05).** A place-only run of `lecut10` (`out/20261205_place_lecut10`, `ta.report` after `design.place`) had 35 failing paths. The worst was −4.14 ns. They were fixed as follows:
* **TX checksum:** the lengths `f_iplen`/`f_len2` are registered from `f_last`. One word multiplexer serves both sums, in a reordered 16-step schedule. The word is registered (`f_wd_r`) and added one cycle later.
* **TX byte stream:** it is fetched as 16-bit halfwords, one ahead (`f_hw`/`f_hwn`), so the byte multiplexer in front of `o_d` is 2:1.
* **TX decisions:**
  * `want_*` are registered and qualified live only by `w_ok`, `rto_r` and `fb_pend_r`;
  * `w_ok` and `mb_age == 3` are themselves registers;
  * the frame contents are selected by the registered mode, because only one `want_*` can be true in a mode;
  * `w_hold` is now set on every `t_state` change (stop, drain, disarm, reset);
  * the RST and drain-timeout stop checks use registered compares and wait for `w_ok`.
* **RX:**
  * the header comparator's expected byte is registered one byte ahead (`rx_exp`/`rx_chk`, with `ix_z`, `ix_47` and `ix_lt47` for the index tests);
  * the jitter sequencer registers |D| before the subtraction (5 steps).
* **`stat_bank`:** clears are processed before adds, and the lowest pending bit is isolated with `x & -x` instead of through the index encoder.
* **`mrv_soc`:**
  * the RX ring's Gray-to-binary conversion of the CPU tail is registered;
  * the first-byte room check is a register (`room_wp`); a ring wrap keeps `wrap_pend` one cycle longer for it;
  * pointer MMIO decodes from the data address `mem_daddr` (= `op_a`), not from the fetch/data address multiplexer.
* **Top:** `rst_core` is registered.
* **`rv32_core`:** a load writes the raw word into `op_a` and finishes through `S_SHIFT`, where it is aligned and extended. The EBR read data no longer runs through the load formatter into the register-file write. Loads take 5 cycles instead of 4.

Placement WNS went from −4.14 ns to −0.60 ns (`place_tc2`, 10527 LE), then to −0.02 ns (`place_tc3`, 10539 LE), then +0.01 ns (`place_tc4`). Every bench still passes.

**Timing closure, rounds 3 and 4 (2026-12-05, full routes).** `route_tc4` was the first full route of these sources; it routed completely in about 13 minutes. The post-route results (setup / hold) were:
* sys125: −0.31 / +0.08 ns;
* sys62: −0.55 / +0.37 ns;
* rx0: −1.47 / −0.62 ns.

The paths still failing after routing were then fixed:
* **RX header decodes** use a 6-bit header index `hx` (saturating at 63) instead of the 11-bit frame index `ix`. The byte strobes (`h_*`: checksum ranges, IP length, fragment, protocol, TCP words, iperf3 pcount) are registered one byte ahead, and the multi-byte fields are shifted in.
* **RX expected bytes:** a 40-bit shift register (`ex_sr`) replaces the 21-way byte multiplexer. It is loaded at the start of each checked region (MAC, EtherType/version, peer IP, local IP, ports) by strobes registered one byte ahead.
* **RX delay line:** the read decision uses registered flags (`dl_nz`, `dl_ge`, `dl_lnz`), computed from the next counts. The tlast bit of the entry being read comes from a 1-bit copy of the tlast column. That copy is read at the next read address and registered (`dl_qlast`), with a bypass for the entry written in the same cycle.
* **Jitter:** the gap test (> 1 s or first datagram) is registered and decided in an extra state.
* **`stat_bank`:** `clr`/`rst` start a 16-cycle sweep that clears the masked words one per cycle. Adds wait for the end of the sweep, so the add priority logic no longer competes with clears.
* **`mrv_soc`:**
  * `rx_ne` is updated one cycle after the pointer write.
  * Copies of RX_WR, RX_RD, TX_WR and TX_UNA are read at a slot decoded directly from `bus_addr`. They serve the SPI push-room and pop checks and the slot status read, so the reset/SPI/CPU slot multiplexer is out of those paths.

| Route | LE | sys125 setup / hold | sys62 setup / hold | rx0 setup / hold | Route time |
|---|---:|---|---|---|---|
| `route_tc4` | 10536 | −312 / +77 ps | −547 / +374 ps | −1470 / −619 ps | ≈ 13 min |
| `route_tc5` | 10494 | +165 / +301 ps | −794 / +341 ps | −1020 / −619 ps | ≈ 15 min |
| `route_tc6` | 10552 | +67 / +392 ps | +602 / +294 ps | −1251 / −619 ps | ≈ 2 h 20 min (router oscillated) |
| **`route_tc7`** | **10582 (88 %)** | **+207 / +81 ps** | **+358 / +115 ps** | **+755 / −619 ps** | **≈ 4 min (18 rounds)** |

`route_tc7` (`out/20261205_202527_route_tc7`) meets setup and hold on every internal path. The only failing paths are the five RGMII RX input pins (`phy0_rxd[3:0]`, `phy0_rx_ctl`), all at −619 ps hold (next paragraph). The TX pin gate passes: all six TX pins arrive at 2925 ps, so `tx_skew_ps` = 0 and `rgmii_io_constrained` = true. Every bench still passes: `tb_fast_path` 362 checks, `tb_rv32_core`, `tb_mrv_soc` 39. `timing_accepted` stays false until the RX hold is resolved.

**RGMII RX hold (rx0, about −0.36 ns in an isolated input-stage test, −0.62 ns in the full design):** the clock path is pad, DCC and global net (≈2.9 ns), against the data path pad + IDDR (≈2.6 ns), with the PHY's RX clock delay assumed by the SDC. `xsIODLY` delay values (bypass, DELAY0…31) do not change the reported slack: STA does not model them. Removing the DCC makes hold worse (−1.13 ns). The same input stage worked on hardware in the DHCP build, so the figure may be pessimistic. The clean fix would switch the PHY to edge-aligned RX (internal RX delay off) with matching SDC input delays. That changes the hardware-validated PHY configuration, so it awaits a decision (docs/05 C2).

**Decision 2026-12-06: waive and test on the board.** The hardware-validated PHY setting (RX delay on, D08:15 = 0x0011) stays.
* **The waiver (`build/timing_waivers.json`, W-RXHOLD-1)** covers only rx0 hold paths whose capture endpoint is one of `phy0_rxd[3:0]_MGIOL/DI` or `phy0_rx_ctl_MGIOL/DI`, with slack ≥ −650 ps.
* **The check (`run_build.ps1`):** it lists every failing hold endpoint (`slack_hold_100.rpt`). It applies the waiver only if all setup slacks are ≥ 0, every negative hold path matches the waiver, and the list is complete. The record then has `timing_accepted: false` and `timing_accepted_with_waivers: true`, plus the waiver and its board check.
* **The slot (`make_fpga_slot.py`):** a release slot is built from such a record only with `--waiver-checked W-RXHOLD-1`. That is given after the board check B-RXH (docs/05 D6b: 20 min of line-rate RX with 0 FCS/RX errors) passed on that build. The slot header then carries a WAIVED flag, and `/api/id` reports `fpga.img = "relw"` instead of `"rel"`.
* **Tested offline** on the `route_tc7` reports: the waiver is applied as expected, and it is refused for a −700 ps path and for a non-RX endpoint.

**Full builds and margin (2026-12-06).** The first full build of the `route_tc7` sources (`release_w1`) failed setup again: sys125 −300 ps and sys62 −423 ps. Only the generated BUILD_ID constant differed, which shows that `route_tc7` had closed with too little margin to survive normal placement variation. Three paths were fixed:
* **`rv32_core`:** the operand select, the immediate, the subtract flag and the legality check depend on `ir` only. They are now registered in `S_A`, so the branch compare and the next-state logic in `S_EXEC` start from flip-flops. No extra cycle.
* **TX generator:** `f_udp` is a register, set together with `f_kind`.
* **TX generator:** the halfword prefetch's "header range" gate (`f_ix[10:6] == 0`) is a register (`f_hdr`).

| Build | LE | sys125 setup / hold | sys62 setup / hold | rx0 setup / hold | Verdict |
|---|---:|---|---|---|---|
| `release_w1` | 10581 | −300 / +68 ps | −423 / +120 ps | +306 / −619 ps | not met |
| `release_w2` | 10581 | +22 / +172 ps | +621 / +58 ps | +648 / −619 ps | met with W-RXHOLD-1, thin margin |
| **`release_w3`** | **10579 (88 %)** | **+359 / +311 ps** | **+993 / +110 ps** | **+776 / −619 ps** | **met with W-RXHOLD-1** |

**`release_w3`** (`out/20261206_134917_release_w3`, BUILD_ID 0x6B1567DD) is the board-test candidate.
* **Timing:** it routed in about 13 minutes (16 rounds). `timing_accepted_with_waivers` is true. The only failing paths are the five waived RX input pins. TX skew is 0 ps.
* **Bitstream:** the `.bit` (192 788 B) carries 324 EBR init lines (the soft-CPU firmware). `jtag_host.py validate-burst` passes offline: 1478 burst lines match the `.bit`.
* **Benches:** all pass: `tb_fast_path` 362 checks, `tb_rv32_core`, `tb_mrv_soc` 39.

Remaining candidates, in order of expected yield:
* An EBR counter bank for the MAC and fast-path counters, using the 3 spare EBR, instead of separate 24/32-bit counters plus copies.
* Option 1's fast-path parser reductions (§8.4).
* Moving the fast-path configuration words into the `mrv_soc` window. The firmware would forward them, or the fast path would read them from EBR.
* A smaller fast-path status read mux.
* Narrower fast-path event counters.

## 9. GD32 resource plan

* Flash: the application package must fit 0x08000C00–0x0800F7FF (header 256 B + up to 60 160 B code), with the factory bootloader kept (see `02_Boot_Flash_Recovery_Plan.md`). The web page is stored gzipped in external Flash, not in GD32 Flash.
* SRAM 8 KiB: stack 1.5 KiB, HTTP parse state 6 × 96 B, iperf3 JSON buffer 1 KiB (parameters ≤ 1 KiB, refused above), journal page buffer 256 B, telemetry snapshot 512 B, SPI DMA buffers 2 × 256 B. Stack and heap watermarks are instrumented (MON-03): stack painted with 0xA5 at boot and the high-water mark reported; no heap.
* CPU busy/idle (MON-03): a SysTick-driven counter accumulates cycles spent in WFI versus total, reported per 1 s interval.
