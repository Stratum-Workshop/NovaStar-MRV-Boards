# MRV308_Rebuild — implementation requirements

Version 1.1 · 2026-12-04 · English version. The equivalent Russian version is [Требования.md](Требования.md).

## 1. Objective and scope

Implement the smallest practical Ethernet/IP subsystem for the existing MRV308 board while retaining all mandatory functions: a basic web interface for five simultaneous users, network time, truthful system telemetry, ICMP ping, interoperable iperf3 throughput tests, and a test journal.

This document is an implementation assignment, not a declaration that these functions already exist. Preliminary hardware findings are in [Preliminary_Telemetry_Report.md](Preliminary_Telemetry_Report.md). The working baseline currently provides DHCP/ARP/IPv4/UDP echo; HTTP, TCP, SNTP, ping and iperf3 have not yet been implemented or accepted.

## 2. Platform and architectural constraints

- **ARC-01:** Target U1 SL2-12E-8F256C: 12032 LE, 48 embedded RAM blocks, two PLLs. U5 is **GigaDevice GD32F330G8U6**, not an STM32. Verify all peripheral definitions against GigaDevice documentation.
- **ARC-02:** Ethernet MAC and the IPv4, ARP, UDP, TCP, ICMP and DHCP data/control paths shall run in FPGA logic. GD32 may implement application-level HTTP responses, sensor acquisition, configuration, boot/loading and persistent logging through a defined FPGA interface. No mandatory network-stack processing or web-server proxy shall be placed on the PC or Pico.
- **ARC-03:** Pico remains a USB service/debug interface to the PC. The final product shall boot and serve the mandatory Ethernet features with Pico and the PC disconnected. Production telemetry shall not require SWD or a halted MCU.
- **ARC-04:** The mandatory release profile uses the first RJ port, U6/MDIO address 2. The second RJ port is an optional build profile, isolated from the default resource budget. External U2 SDRAM may be used only after its board pinout, controller and memory test are verified; the current Ethernet baseline does not use it.
- **ARC-05:** Preserve a verified recovery path for original MCU, FPGA, Pico and external Flash images. Define the production boot sequence, image/partition manifest, checksums and rollback procedure before persistent programming. Do not treat FF-filled Flash as an automatically available partition.

## 3. Resource optimization

- **OPT-01:** Minimize LE, registers, embedded/distributed RAM, clocks, latency and avoidable buffering subject to mandatory functionality and timing closure. Do not achieve savings by silently dropping a required feature.
- **OPT-02:** Reference measurements: the existing diagnostic build occupies **7968/12032 LE and 9 RAM blocks**; its earlier build without frame capture occupies **7478 LE and 7 RAM blocks**. These are comparison baselines, not a measured cost of standalone IPv4 or a guarantee for the expanded feature set.
- **OPT-03:** Produce an ablation table for: one/two ports; release/diagnostic profiles; buffer depths; TCP connection/window limits; HTTP application placement; and relevant core alternatives. Compare identical features, target chip, tools and timing constraints. Select the smallest passing configuration and explain retained overhead.
- **OPT-04:** Remove unused ports, protocol branches, test generators and frame-capture logic from the release profile. Share parsers, checksums and suitable buffers where this preserves throughput and isolation. Derive counter/buffer widths from bounded requirements.
- **OPT-05:** Report final post-route LE, RAM, PLL, I/O, clock frequencies, setup/hold slack, tool version and build options. Constrain RGMII input/output timing and CDC paths; a positive internal-only STA result is insufficient for final timing acceptance.
- **OPT-06:** Do not promise a fixed percentage of SL2 resources from another FPGA's LUT counts. The expanded design must fit the actual device and pass all tests. If it cannot, provide measured alternatives and a concrete scope/architecture decision before reducing requirements.

## 4. Network identity and operation

- **NET-01:** Implement stable IPv4 connectivity, ARP and DHCP with retries, lease renewal/rebinding, expiry handling and recovery after cable reconnect or server loss. Expose actual IP, mask, gateway, DHCP server and lease state. A configurable static IPv4 fallback may be provided and must be clearly identified.
- **NET-02:** Use a stable, unique per-board MAC, retained across reboots. The fixed locally administered baseline test MAC is not a production allocation policy.
- **NET-03:** Validate PHY IDs, negotiated speed/duplex and link state. Apply and read back PHY timing after the last relevant reset. The current tested FPGA image works with **D08:11=0109 and D08:15=0011**; 0019 stopped reception in the preliminary check. Revalidate timing for every changed FPGA implementation rather than assuming these values are universal.
- **NET-04:** Handle malformed/truncated packets, invalid checksums, closed ports, disconnects, idle TCP peers, retransmissions and bounded resource exhaustion without corrupting other clients or deadlocking the board.
- **NET-05:** Use bounded queues and explicit overflow/drop counters. Distinguish negotiated link speed, MAC traffic rate, application goodput and measured benchmark throughput.
- **NET-06:** Advertise the exact device name **`MRV308_Rebuild`** in DHCP Host Name option 12 and use it in the web title and test journal. Verify that the router's fresh client list actually shows this name for the board's MAC/IP, instead of an unnamed or MAC-only entry. Do not silently substitute a different display name. DNS registration/aliases, if added, are a separate feature.

## 5. Basic web interface and five simultaneous users

- **WEB-01:** Serve a self-contained LAN web interface from the board's address. Provide Overview, Network, Sensors, Diagnostics and Test Journal views; a small single-page layout is acceptable. No Internet CDN, external web server or connected PC shall be required.
- **WEB-02:** Support **five independent simultaneous browser sessions**, not merely five sequential page loads or five HTTP requests. All five shall receive live state during an active throughput test. This requirement concerns concurrent users; it does not itself require five user accounts.
- **WEB-03:** Plan connection capacity for browser behavior and benchmark connections. iperf3 uses a TCP control connection even for UDP, and a separate data connection for TCP. A compact design with one persistent connection per browser needs at least seven established TCP connections for five browsers plus a single TCP benchmark; budget at least eight slots or demonstrate an equivalent bounded design. Browser asset requests and reconnects must also be handled.
- **WEB-04:** Default telemetry refresh is 1 s. During a benchmark, visible data age should remain at most 2 s. Bound the outstanding request count per client; handle an additional client with a clear busy/retry response rather than a reset or indefinite queue.
- **WEB-05:** Prefer small inline/cached assets and compact telemetry payloads. HTTP keep-alive, polling or another bounded mechanism is acceptable if five-user tests pass. Show units, sample timestamp, source, validity and calibration status. Unsupported values shall be N/A with a reason, never fabricated zeroes.
- **WEB-06:** Provide start/stop controls and progress/results for diagnostics. Allow one throughput job at a time; all users see the same job identifier and state. A competing start request must return an explicit busy result. Bound request sizes and idle timeouts. Any later authentication/TLS extension must have a separate resource assessment.

## 6. Network time

- **TIME-01:** Acquire UTC from a configurable LAN or Internet NTP server using a validated NTP/SNTP client. Check response source, mode, stratum, synchronization state and correspondence to the request. Use timeouts, retry/backoff and periodic resynchronization.
- **TIME-02:** Show UTC/local display time, synchronization state, server, last successful sync, sample age and estimated offset/uncertainty when available. The initial local display timezone is Europe/Moscow; store journal timestamps in UTC.
- **TIME-03:** Maintain monotonic uptime independently of wall-clock adjustments. Before synchronization, label wall time invalid; journal events shall still have boot/session ID and monotonic time. On NTP loss, show holdover/stale state rather than a falsely synchronized clock.
- **TIME-04:** Handle reboot, server failure and time corrections. Use a representation that handles NTP era/Unix timestamp rollover appropriately. Initial LAN acceptance target: displayed UTC within 1 s of the reference after synchronization; measure and report the achieved accuracy rather than claiming precision from the protocol alone.

## 7. System telemetry

- **MON-01:** For each installed component expose identity/version, capacity/configuration, operating state, available activity/error metrics, source and validity. Separate **static FPGA resource occupation** from runtime activity. A parallel FPGA has no automatically meaningful CPU-style overall load percentage.
- **MON-02:** FPGA: report build ID, static LE/RAM/PLL use, uptime, reset cause/epoch, clock/PLL status, per-module busy/backpressure or FIFO occupancy/watermarks where instrumented, and network error/drop counters. Define each activity ratio and its measurement interval.
- **MON-03:** GD32: report firmware/core clock, running/debug-halted state, measured CPU busy/idle ratio and SRAM/stack/heap watermarks only after explicit instrumentation. Firmware image size and reserved memory are static quantities, not runtime utilization. Distinguish watchdog/reset events and sensor acquisition faults.
- **MON-04:** Pico, when attached: show it as an external service interface, with bridge version, configured clock, USB state and instrumented activity/memory figures. Pico telemetry must not be presented as an MRV308 power rail or FPGA temperature. Its absence shall not break the product.
- **MON-05:** Per Ethernet port expose link, negotiated speed/duplex, RX/TX packets and bytes, rates over a stated interval, FCS/errors/drops and TCP/UDP/ARP/DHCP counters. Define whether byte counts include headers/FCS/preamble. Use atomic snapshots and overflow/reset handling; canonical long-term totals must not wrap unnoticed.
- **MON-06:** Provide voltage measurements only for physically verified ADC/sensor paths. PA2 power-sense input, PB0/J12(2), PB1/RT1 node and GD32 internal reference have been read in preliminary tests. Convert board input voltage only with a documented/calibrated divider relationship. Do not use the digitally level-shifted Pico GP0 path as an analog voltmeter.
- **MON-07:** GD32's internal temperature channel is readable, but the typical-formula result requires calibration for absolute temperature. PB1/RT1 requires identification of the sensor, divider and transfer curve before reporting degrees. No documented FPGA or PHY temperature/rail readout has been confirmed. Display these as unavailable unless a verified sensor path is added.
- **MON-08:** Pico ADC channels 2, 3 and 4 saturated at 4095 in preliminary tests; no valid voltage or temperature was established. Resolve the cause and cross-check against a meter before enabling such measurements.
- **MON-09:** Every analog metric shall include raw value, conversion/calibration version, engineering units, sample time, averaging and quality/fault state. Calibrate at verified test points; sensor faults must not be converted into apparently valid engineering values.
- **MON-10:** For external Flash, SDRAM and display/output logic show capacity, configured/unused state, verified partition/buffer occupation and controller errors/activity where instrumented. The present build does not use external SDRAM or the display datapath. Do not invent utilization figures for unconfigured hardware or equate Flash image size with dynamic RAM usage.

## 8. Ping and maximum-throughput testing

- **TEST-01:** Respond to normal PC ICMP Echo Requests. Provide a board-initiated ping test to a selected LAN peer, with bounded count, packet size, interval and timeout; show sent/received/loss and min/mean/max RTT.
- **TEST-02:** Implement actual **iperf3 server compatibility** on TCP port 5201, including its control handshake, parameters, state transitions and result exchange. A raw UDP generator or echo server is not iperf3. Pin supported client version(s) and verify interoperability with an unmodified client.
- **TEST-03:** Mandatory modes: TCP forward and reverse (`-R`), UDP forward and reverse, one data stream (`-P 1`), configurable bounded duration/UDP bitrate/payload size, and JSON results (`-J`) from the PC. Additional parallel streams and simultaneous bidirectional mode are optional profiles and must be separately budgeted.
- **TEST-04:** The web UI shall start an equivalent board-client test against a peer running an iperf3 server, and display board-server tests initiated from the PC. A test always identifies both endpoints and direction. Testing two other LAN devices requires cooperation from those endpoints; the board shall not claim to measure an arbitrary third-party path by observing its own link.
- **TEST-05:** Display protocol, endpoints, direction, negotiated speed, duration, transferred application bytes, interval/average bitrate, UDP loss/jitter/out-of-order and TCP retransmission/window information where available. Mark unsupported or estimated fields and identify sender versus receiver figures.
- **TEST-06:** Publish sustained 30 s results in both directions. On a verified uncongested end-to-end Gigabit path with MTU 1500, initial optimization goals are ≥900 Mbit/s UDP goodput at low measured loss and ≥850 Mbit/s TCP goodput. These are engineering goals to validate, not already achieved results or unconditional guarantees on an unknown LAN. Final report shall include actual ceilings, limiting link/host factors and the resource/performance trade-off.
- **TEST-07:** Keep five web sessions and telemetry responsive during tests. Reserve bounded control-plane service so ping, DHCP renewal and NTP do not starve. Handle cancellation, client disappearance, cable disconnect and resource exhaustion; retain partial/error results.
- **TEST-08:** Current IP 192.168.1.60 is a DHCP lease, not a permanent assumption. Before PC tests check the physical NIC, route and VPN exception for the actual address. Record NIC/OS/client version, MTU and complete test command.

Example PC acceptance commands (replace `<BOARD_IP>` with the actual address):

```text
ping <BOARD_IP>
iperf3 -c <BOARD_IP> -P 1 -t 30 -J
iperf3 -c <BOARD_IP> -P 1 -t 30 -R -J
iperf3 -c <BOARD_IP> -u -b 100M -l 1400 -t 30 -J
iperf3 -c <BOARD_IP> -u -b 100M -l 1400 -t 30 -R -J
```

Increase UDP offered load in measured steps; 100M above is a starting point, not the maximum target. Optional `-B <PC_LAN_IP>` selects the client source address.

## 9. Test journal and persistence

- **LOG-01:** Record every completed, cancelled and failed diagnostic job: unique ID, boot/build ID, initiator/session, endpoints, parameters/command, start/end UTC and time-validity flag, monotonic duration, interval samples, summary, error/cancel reason and relevant before/after counters.
- **LOG-02:** Show current and historical jobs, filtering and JSON/CSV export. Initial storage target: at least 1000 job summaries plus bounded interval detail; expose actual retention limits and overwrite policy.
- **LOG-03:** Retain history across board power cycles in a defined Flash partition. Use a bounded journal/ring, sequence numbers, integrity checks, wear-conscious batching and recovery from an interrupted write. Document the maximum possible tail loss and preserve completed summaries. Do not write per Ethernet packet or erase factory/calibration areas implicitly.

## 10. Work packages and acceptance

1. **DEL-01 — Baseline/recovery:** verify backups, reproduce current networking, inventory telemetry and known pinout; publish the boot/Flash/interface plan.
2. **DEL-02 — Optimization study:** measure the OPT-03 matrix, select the single-port release architecture and budget five-user HTTP plus iperf3 before adding optional features.
3. **DEL-03 — Protocols:** implement robust DHCP/ARP/IPv4/ICMP/UDP/TCP, device name and PHY initialization; then NTP and bounded HTTP/application interfaces.
4. **DEL-04 — Telemetry:** implement counters and sampling without debug halt, validate conversions/calibration and unavailable/fault states.
5. **DEL-05 — UI/diagnostics/journal:** integrate five-session web operation, interoperable iperf3/ping, persistence and export.
6. **DEL-06 — Final evidence:** deliver source, constraints, build scripts/options, release/debug images, partition map, register/API descriptions, test fixtures, commands, raw results, resource/timing reports and rollback instructions.

Acceptance includes: cold boot with Pico/PC absent; DHCP name `MRV308_Rebuild` visible in a fresh router client list; lease renewal/server loss; cable reconnect; five independent browsers for at least 30 min; a sixth client handled cleanly; five browsers during throughput tests; ping and stock iperf3 in all mandatory modes; NTP success/failure/holdover; sensor fault/N/A and calibration checks; journal survival after power cycles and interrupted writes. Final functionality must fit the chip and pass constrained post-route timing. No feature is accepted solely from simulation, a synthesis percentage or a screenshot.

## 11. Materials and inputs

### Already available

| Item | Purpose / location |
|---|---|
| Powered MRV308 and Pico | Pico SWD and JTAG verified on hardware; USB-Blaster removed and unnecessary for the verified FPGA SRAM operations. [JTAG report (Russian)](Отчёт_Pico_JTAG_2026-12-04.md) |
| Full original backups and verified restoration | `Investigation_2026-12-02/MRV308_full_backups_with_MCU_PicoSWD_20261202.zip`, `dumps/` |
| Working FPGA network sources and evidence | `Investigation_2026-12-02/dhcp_fpga_2026-12-03/`, `MRV308_DHCP_FPGA_verified_20261203.zip` |
| Confirmed wiring | `FPGA-Connection-Workbench-v4/RX708_3.fpgamap.json`; `Investigation_2026-12-02/analysis/FPGA_CONFIRMED_PINOUT.csv` |
| Local datasheets and MCU/FPGA analysis | `Documents/`; `Investigation_2026-12-02/analysis/`; `SWD_PICO_REPORT_RU.md` |
| Preliminary telemetry evidence | `Investigation_2026-12-02/telemetry_2026-12-03/` and the separate bilingual reports |
| Existing development tools | HqFPGA, `Investigation_2026-12-02/jtag_pico_2026-12-04/jtag_host.py` and Pico RAM bridge 6.0; the previous `SVF_OpenOCD_Test` bundle/DLL remains an alternative for USB-Blaster; Pico SDK/toolchain/picotool, Python/pyserial, Icarus Verilog; record exact versions |

`SL2-12E-8F256C_pinout.html` includes development-board overlays: only verified MRV308 connections may be used. The old Pico pinout text says GP29→J12(2); the user corrected this to **GP28**. GP0 is connected through a level shifter and is not an analog supply measurement path.

### Required for implementation/acceptance

- A controlled LAN with known link speeds, a DHCP/router client-list view, a reachable NTP server, suitable cables and a PC/peer with a version-pinned stock iperf3 client/server. Check the actual Windows build or use a documented supported test host; record any VM/WSL networking limits.
- A multimeter and identified safe test points for supply/ADC calibration; the user measured MRV308 input **4.89 V** and Pico supply **4.66 V**, with the Pico probe point unspecified.
- Original-core licenses/notices and primary protocol documentation; retain licenses for reused RTL.

### Conditional materials

- RT1 identification, divider values and sensor transfer curve, or a calibrated external thermometer for temperature calibration.
- External temperature/voltage/current sensors and verified wiring if direct FPGA/PHY temperatures, additional rails or power consumption are required. A nearby board sensor does not automatically measure FPGA junction temperature; current/power require actual current sensing.
- Logic analyzer for SPI/SWD/UART; suitable oscilloscope/probes and access to signals for RGMII timing investigation.
- SDRAM pin mapping, datasheet/controller and memory test only if internal memory is insufficient. Additional hardware changes must be documented before use.

## 12. Primary references

- [iperf3 invocation/control and data connections](https://software.es.net/iperf/invoking.html)
- [iperf3 source and supported protocol implementation](https://github.com/esnet/iperf)
- [NTPv4 specification, RFC 5905](https://www.rfc-editor.org/rfc/rfc5905)
- [DHCP options including Host Name, RFC 2132](https://www.rfc-editor.org/rfc/rfc2132)
- [GigaDevice GD32F3x0 User Manual Rev. 3.3](https://www.gd32mcu.com/data/documents/userManual/GD32F3x0_User_Manual_Rev3.3.pdf)

Use the local GD32F330 datasheet for device-specific analog parameters. This assignment does not authorize replacing measurements with typical datasheet values presented as measured results.
