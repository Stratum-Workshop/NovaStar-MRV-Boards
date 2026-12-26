"""MRV308_Rebuild - volatile bring-up of the Rebuild FPGA image through rebuild-6.1.

STATUS: written offline 2026-12-03, not run. 2026-12-05 (audit 07 finding 4): the Pico image
is now rebuild-6.1 = pico_bridge6/bridge6.c + the hardware-verified FPGA JTAG
(pico_jtag/jtag_extra.inc), compiled with Pico SDK 2.3.1; the SRAM load goes through the same
Pico with host/jtag_host.py instead of a USB-Blaster.

The GD32 is halted at its reset vector (bridge 'h'), so this script does what
fw/main.c would do after loading the FPGA: it checks MAGIC/BUILD_ID, sets the RGMII delays,
writes the MAC (derived from the GD32 UID exactly as fw/store.c does), static fallback,
ports and timeouts, then releases the network reset with NET_CTRL and keeps the link bits
updated from the PHY. Nothing persistent is written: the FPGA image is in SRAM (JTAG),
the GD32 Flash is not touched, and 'release' lets the factory firmware boot again, which
reconfigures the FPGA from the factory image.

Order on the bench (test plan N-1, P-1, P-2):
  1. load rebuild-6.1 into Pico RAM  picotool load -x pico_bridge6/artifacts/mrv308_rebuild_bridge.elf
  2. python rebuild_bridge.py halt            GD32 caught at its reset vector, PA4 -> output
  3. load the Rebuild SRAM image over the same Pico's JTAG (GP18-21):
       python jtag_host.py burst --svf <out>/mrv308_rebuild_burst.svf --record <out>/build_record.json
     The burst SVF carries the EBR initialisation (soft-CPU firmware); the row SVF does not
     (audit 07 finding 2). 'halt' leaves PB4 undriven, as in earlier loads, because PB4 is
     both MDC and the FPGA DCLK; the first PHY access (inside 'bringup') turns it into MDC,
     so run no bridge command other than the J (JTAG) ones before 'bringup'. Then check
     before anything else that RAM-backed registers read their nonzero defaults and the
     soft-CPU restart counter stays put (the EBR functional gate, docs/05 G-EBR).
  4. python rebuild_bridge.py bringup [--build-id 0x...] [--listen]
  5. python rebuild_bridge.py watch --seconds 120 --until-bound
  6. python rebuild_bridge.py ping --target 192.168.1.1 --count 4      (board-initiated, P-2)
  7. python rebuild_bridge.py release         factory firmware boots again

TCP listeners stay off by default: with the GD32 halted nobody would serve the accepted
connections. --listen enables them for TCP-engine tests (connections then idle out).
"""
import argparse
import datetime
import ipaddress
import json
import pathlib
import struct
import sys
import time

FW = ("rebuild-6.1", "rebuild-6.2")
ROOT = pathlib.Path(__file__).resolve().parent.parent
FINAL = {"?": {"rebuild_bridge"}, "h": {"halted"}, "z": {"released"}, "R": {"fpga_read"}, "W": {"fpga_write"},
         "S": {"fpga_snapshot"}, "V": {"fpga_events"}, "j": {"phy_access"}, "m": {"mem"}, "Q": {"board_power"}}
# rtl/mrv308_rebuild_top.v register map (mirrors fw/fpga_link.h)
MAGIC, BUILD_ID, BUILD_UNIX, FEATURES, STATIC2, CLOCK, UPTIME = 0x0000, 0x0004, 0x0008, 0x000C, 0x0010, 0x0014, 0x0018
SNAP_UPTIME, MAC_HI, NET_CTRL, HOSTNAME = 0x0020, 0x0100, 0x0106, 0x0108
CPU_RESTARTS = 0x002C                              # {CPU_RESTARTS16, 0} (rtl/mrv308_rebuild_top.v)
STATIC_IP, STATIC_MASK, STATIC_GW, BOOT_COUNT = 0x0128, 0x012C, 0x0130, 0x0134
DHCP, DHCP_CNT, COUNTERS = 0x0140, 0x016C, 0x0200
TCP_PORTS, TCP_LISTEN, TCP_IDLE, TCP_RTO, MBX_PORTS = 0x0500, 0x0504, 0x0508, 0x050C, 0x0600
PING_TARGET, PING_ID_SIZE, PING_CNT_INT, PING_TIMEOUT, PING_GO, PING_BUSY = 0x0700, 0x0704, 0x0708, 0x070C, 0x0710, 0x0712
PING_SENT, PING_RES, PING_POP = 0x0714, 0x071C, 0x0724
FPGA_MAGIC = 0x4D524231
NET_EN, NET_STATIC_FB, NET_STATIC_ONLY, NET_LINK, NET_FDX = 0x01, 0x02, 0x04, 0x08, 0x40
CTR_NAMES = ["rx_frames", "rx_bytes", "rx_fcs", "rx_err", "rx_fifo_drop", "tx_frames", "tx_bytes", "arp_fail",
             "ip_bad_hdr", "ip_bad_csum", "udp_rx", "udp_noport", "tcp_rx", "tcp_bad", "tcp_noslot", "tcp_ooo",
             "tcp_tx", "tcp_rst", "tcp_retx", "tcp_busy503", "tcp_busy_drop", "tcp_accept", "slow_busy_cyc", "spi", "ip_other"]
DHCP_STATES = ["init", "selecting", "requesting", "bound", "renewing", "rebinding", "init-reboot", "static"]
PHY = 2                                   # port 1 = U6 at MDIO address 2 (CLKOUT source)
UID_BASE = 0x1FFFF7AC


def crc32c(data):
    c = 0xFFFFFFFF
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ (0x82F63B78 if c & 1 else 0)
    return c ^ 0xFFFFFFFF


def mac_from_uid(uid_words):
    """Same derivation as fw/store.c mac_from_uid (docs/02 §7)."""
    buf = bytearray(struct.pack("<3I", *uid_words) + b"MRV308")
    h1 = crc32c(buf)
    buf[0] ^= 0x5A
    h2 = crc32c(buf)
    return bytes([0x02, h1 >> 24 & 255, h1 >> 16 & 255, h1 >> 8 & 255, h1 & 255, h2 >> 24 & 255])


class Bridge:
    def __init__(self, port, log):
        import serial
        from serial.tools.list_ports import comports
        if not port:
            end = time.monotonic() + 15            # a RAM image just loaded is still enumerating
            while True:
                ports = [p.device for p in comports() if p.vid == 0x2E8A]
                if len(ports) == 1 or time.monotonic() > end:
                    break
                time.sleep(0.5)
            if len(ports) != 1:
                sys.exit(f"expected exactly one Pico, found {ports} after 15 s")
            port = ports[0]
        self.s = serial.Serial(port, 115200, timeout=1)
        self.s.reset_input_buffer()
        self.log = open(log, "a", encoding="utf-8")

    def cmd(self, line, timeout=30):
        self.s.write((line + "\n").encode())
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            raw = self.s.readline()
            if not raw.strip():
                continue
            r = json.loads(raw)
            self.log.write(json.dumps({"utc": datetime.datetime.now(datetime.timezone.utc).isoformat(), "tx": line, "rx": r}) + "\n")
            self.log.flush()
            if "error" in r or r.get("kind") in FINAL[line[0]]:
                return r
        raise RuntimeError(f"timeout on {line!r}")

    def must(self, line, **expect):
        r = self.cmd(line)
        if "error" in r or any(r.get(k) != v for k, v in expect.items()):
            raise RuntimeError(f"{line!r} -> {r}")
        return r

    # FPGA register link
    def read(self, addr, n):
        out = b""
        while len(out) < n:
            k = min(256, n - len(out))
            out += bytes.fromhex(self.must(f"R {addr + len(out):04x} {k}", ok=True)["hex"])
        return out

    def write(self, addr, data):
        for o in range(0, len(data), 64):
            self.must(f"W {addr + o:04x} {data[o:o + 64].hex()}", ok=True)

    def rd32(self, a):
        return struct.unpack(">I", self.read(a, 4))[0]

    def wr32(self, a, v):
        self.write(a, struct.pack(">I", v))

    def wr16(self, a, v):
        self.write(a, struct.pack(">H", v))

    def wr8(self, a, v):
        self.write(a, bytes([v]))

    # PHY
    def phy(self, page, reg, value=None):
        c = f"j {PHY} {page:x} {reg:x}" + ("" if value is None else f" {value:x}")
        return self.must(c, success=True)


def ip(v):
    return str(ipaddress.IPv4Address(v))


def link_bits(b):
    st = int(b.phy(0xA43, 0x1A)["after"], 16)     # page A43 reg 1A: b2 link, b3 duplex, b5:4 speed
    link, fdx, speed = st >> 2 & 1, st >> 3 & 1, st >> 4 & 3
    return st, (NET_LINK if link else 0) | (speed << 4) | (NET_FDX if fdx else 0)


def cmd_bringup(b, a):
    magic, build, bunix = b.rd32(MAGIC), b.rd32(BUILD_ID), b.rd32(BUILD_UNIX)
    print(f"FPGA magic 0x{magic:08X} build 0x{build:08X} built {datetime.datetime.fromtimestamp(bunix, datetime.timezone.utc):%Y-%m-%d %H:%M} UTC")
    if magic != FPGA_MAGIC:
        sys.exit("MAGIC is not 'MRB1': the Rebuild image is not loaded (or the SPI link does not work)")
    if a.build_id is not None and build != a.build_id:
        sys.exit(f"BUILD_ID 0x{build:08X} differs from the expected 0x{a.build_id:08X}")
    # EBR functional gate (audit 07 finding 2). MAGIC/BUILD_ID are hardware registers and DONE
    # only proves configuration: with the soft-CPU firmware missing from EBR (row SVF) the CPU
    # traps and restarts endlessly (the audit saw 20178) and the RAM-backed window reads zero.
    # fpga_fw/main.c writes the hostname into the window at start, so it must read back.
    r0 = b.rd32(CPU_RESTARTS) >> 16
    time.sleep(2)
    r1 = b.rd32(CPU_RESTARTS) >> 16
    host0 = b.read(HOSTNAME, 32).split(b"\0")[0].decode("ascii", "replace")
    print(f"EBR gate: soft-CPU restarts {r0} -> {r1} over 2 s, window hostname {host0!r}")
    if r1 != r0 or host0 != "MRV308_Rebuild":
        msg = "EBR gate FAILED: the soft-CPU firmware is not running (EBR not initialised? use the burst SVF)"
        if not a.no_ebr_gate:
            sys.exit(msg + "; nothing was written")
        print("WARNING: " + msg + " (--no-ebr-gate: continuing for diagnosis)")
    # RGMII delays (NET-03): D08:11 = 0x0109 and D08:15 = 0x0011 are the pair that worked with
    # the DHCP image (Requirements.md NET-03); 0x0019 stopped reception. The default used to
    # OR 0x0008 into the RX register, which turns 0x0011 into exactly that failing 0x0019
    # (2026-12-04 audit, issue 5). Every new FPGA build needs its own validation: sweep with
    # --tx-delay / --rx-delay and record the passing pair for make_fpga_slot.py --phy-tx/--phy-rx.
    tx_old, rx_old = int(b.phy(0xD08, 0x11)["after"], 16), int(b.phy(0xD08, 0x15)["after"], 16)
    tx = a.tx_delay if a.tx_delay is not None else 0x0109
    rx = a.rx_delay if a.rx_delay is not None else 0x0011
    if a.tx_delay is None or a.rx_delay is None:
        print("NOTE: PHY delays default to the DHCP image's pair 0x0109/0x0011, not validated for this build")
    b.phy(0xD08, 0x11, tx)
    b.phy(0xD08, 0x15, rx)
    clk = int(b.phy(0xA43, 0x19)["after"], 16)
    print(f"PHY delays tx 0x{tx_old:04X}->0x{tx:04X} rx 0x{rx_old:04X}->0x{rx:04X}; CLKOUT 25 MHz: {(clk & 0x801) == 1}")
    uid = [int(b.must(f"m {UID_BASE + 4 * i:08x}", ok=True)["value"], 16) for i in range(3)]
    mac = bytes.fromhex(a.mac.replace(":", "")) if a.mac else mac_from_uid(uid)
    print("UID", " ".join(f"{w:08X}" for w in uid), "-> MAC", mac.hex(":"))
    b.write(MAC_HI, mac)
    st_ip = int(ipaddress.IPv4Address(a.static_ip)) if a.static_ip else 0
    b.wr32(STATIC_IP, st_ip)
    b.wr32(STATIC_MASK, int(ipaddress.IPv4Address(a.static_mask)))
    b.wr32(STATIC_GW, int(ipaddress.IPv4Address(a.static_gw)) if a.static_gw else 0)
    b.wr16(BOOT_COUNT, 0)
    b.wr32(TCP_PORTS, (80 << 16) | 5201)
    b.wr32(TCP_IDLE, (5000 << 16) | 30000)
    b.wr32(TCP_RTO, (200 << 16) | (6 << 8))
    b.wr32(MBX_PORTS, 0)
    b.wr8(TCP_LISTEN, 0x03 if a.listen else 0x00)
    phy_st, lb = link_bits(b)
    ctrl = NET_EN | (NET_STATIC_FB if st_ip else 0) | lb
    b.wr8(NET_CTRL, ctrl)                          # releases the network reset
    back = b.read(MAC_HI, 7)
    host = b.read(HOSTNAME, 32).split(b"\0")[0].decode("ascii", "replace")
    print(f"NET_CTRL 0x{ctrl:02X} (PHY status 0x{phy_st:04X}); read back MAC {back[:6].hex(':')} ctrl 0x{back[6]:02X}; hostname {host!r}")
    if back[:6] != mac or back[6] != ctrl:
        sys.exit("register read-back mismatch")
    b.cmd("V")                                     # clear sticky events
    return 0


def sample(b):
    b.must("S", ok=True)
    clk = b.read(CLOCK, 1)[0]
    up = struct.unpack(">Q", b.read(SNAP_UPTIME, 8))[0] & 0xFFFFFFFFFFFF
    d = b.read(DHCP, 44)
    dc = struct.unpack(">6I", b.read(DHCP_CNT, 24))
    ctr = struct.unpack(">25I", b.read(COUNTERS, 100))
    w = lambda o: struct.unpack_from(">I", d, o)[0]
    return {"uptime_s": round(up / 1e6, 3), "clock": {"pll_lock": clk & 1, "pll_lost": clk >> 1 & 1, "rx_alive": clk >> 2 & 1, "rx_lost": clk >> 3 & 1},
            "dhcp": {"state": DHCP_STATES[d[0] & 7], "source": ["none", "dhcp", "static"][d[1] % 3], "ip": ip(w(4)), "mask": ip(w(8)),
                     "gw": ip(w(12)), "dns": ip(w(16)), "ntp": ip(w(20)), "server": ip(w(24)), "lease": w(28), "lease_left": w(40),
                     "discover_offer_request_ack_nak_bad": list(dc)},
            "counters_raw": dict(zip(CTR_NAMES, ctr))}


def cmd_watch(b, a):
    stop, last_link = time.monotonic() + a.seconds, 0.0
    ctrl = b.read(NET_CTRL, 1)[0]
    while time.monotonic() < stop:
        if time.monotonic() - last_link > 2:       # what fw/main.c link_poll does
            last_link = time.monotonic()
            _, lb = link_bits(b)
            new = (ctrl & ~(NET_LINK | 0x30 | NET_FDX)) | lb
            if new != ctrl:
                ctrl = new
                b.wr8(NET_CTRL, ctrl)
                print(f"NET_CTRL -> 0x{ctrl:02X}")
        s = sample(b)
        print(json.dumps(s if a.verbose else {k: s[k] for k in ("uptime_s", "clock", "dhcp")}), flush=True)
        if a.until_bound and s["dhcp"]["state"] == "bound":
            (ROOT / "evidence" / "bridge6" / "leased_address.json").write_text(json.dumps(s, indent=1))
            print("bound: evidence/bridge6/leased_address.json")
            return 0
        time.sleep(1)
    return 0 if not a.until_bound else 1


def cmd_ping(b, a):
    tgt = int(ipaddress.IPv4Address(a.target))
    b.wr32(PING_TARGET, tgt)
    b.wr32(PING_ID_SIZE, (0x5252 << 16) | a.size)
    b.wr32(PING_CNT_INT, (a.count << 16) | a.interval_ms)
    b.wr32(PING_TIMEOUT, a.timeout_ms * 1000)
    b.wr8(PING_GO, 1)
    rtts, t0 = [], time.monotonic()
    while time.monotonic() - t0 < a.count * (a.interval_ms + a.timeout_ms) / 1000 + 5:
        r = b.read(PING_RES, 8)
        if r[0]:
            seq, rtt = struct.unpack_from(">H", r, 2)[0], struct.unpack_from(">I", r, 4)[0]
            rtts.append(rtt)
            print(f"reply seq {seq} rtt {rtt / 1000:.3f} ms", flush=True)
            b.wr8(PING_POP, 1)
            continue
        if not b.read(PING_BUSY, 1)[0]:
            break
        time.sleep(0.05)
    sent = struct.unpack(">H", b.read(PING_SENT, 2))[0] & 0x3FF
    print(json.dumps({"target": a.target, "sent": sent, "received": len(rtts),
                      "rtt_ms": [min(rtts) / 1000, sum(rtts) / len(rtts) / 1000, max(rtts) / 1000] if rtts else None}))
    return 0 if rtts else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("action", choices=["info", "halt", "bringup", "watch", "ping", "regs", "release", "power"])
    ap.add_argument("--state", choices=["on", "off", "cycle"], help="power: GP14 relay (omit to query)")
    ap.add_argument("--port")
    ap.add_argument("--build-id", type=lambda s: int(s, 0))
    ap.add_argument("--mac", help="override the UID-derived MAC, aa:bb:cc:dd:ee:ff")
    ap.add_argument("--static-ip"), ap.add_argument("--static-mask", default="255.255.255.0"), ap.add_argument("--static-gw")
    ap.add_argument("--tx-delay", type=lambda s: int(s, 0)), ap.add_argument("--rx-delay", type=lambda s: int(s, 0))
    ap.add_argument("--listen", action="store_true", help="enable the HTTP/iperf3 TCP listeners")
    ap.add_argument("--no-ebr-gate", action="store_true",
                    help="bringup: continue although the soft-CPU firmware is not running (diagnosis only)")
    ap.add_argument("--seconds", type=int, default=120)
    ap.add_argument("--until-bound", action="store_true")
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--target"), ap.add_argument("--count", type=int, default=4), ap.add_argument("--size", type=int, default=56)
    ap.add_argument("--interval-ms", type=int, default=1000), ap.add_argument("--timeout-ms", type=int, default=1000)
    ap.add_argument("--addr", type=lambda s: int(s, 0)), ap.add_argument("--len", type=int, default=16)
    a = ap.parse_args()
    ev = ROOT / "evidence" / "bridge6"
    ev.mkdir(parents=True, exist_ok=True)
    b = Bridge(a.port, ev / "bridge6_log.jsonl")
    info = b.must("?")
    if info.get("version") not in FW:
        sys.exit(f"Pico runs {info.get('version')!r}, expected {FW}")
    if a.action == "info":
        print(json.dumps(info, indent=1))
        return 0
    if a.action == "power":
        if info.get("power_gpio") != 14 or not info.get("power_active_high"):
            sys.exit("this bridge does not advertise the GP14 active-high relay")
        if a.state == "cycle":
            print(b.must("Q 0"))
            time.sleep(1)
            print(b.must("Q 1"))
            time.sleep(3)
        else:
            print(b.must("Q " + {None: "?", "on": "1", "off": "0"}[a.state]))
        return 0
    if a.action == "halt":
        r = b.must("h", success=True)
        print(r)
        print("GD32 halted at its reset vector, PA4 drives the FPGA chip select. Load the Rebuild "
              "SRAM image with host/jtag_host.py now (no MDIO commands during the load: PB4 is also DCLK).")
        return 0
    if a.action == "release":
        print(b.cmd("z"))
        return 0
    if a.action == "bringup":
        return cmd_bringup(b, a)
    if a.action == "watch":
        return cmd_watch(b, a)
    if a.action == "ping":
        if not a.target:
            ap.error("--target required")
        return cmd_ping(b, a)
    if a.action == "regs":
        if a.addr is None:
            ap.error("--addr required")
        print(b.read(a.addr, a.len).hex(" "))
        return 0
    return 2


if __name__ == "__main__":
    sys.exit(main())
