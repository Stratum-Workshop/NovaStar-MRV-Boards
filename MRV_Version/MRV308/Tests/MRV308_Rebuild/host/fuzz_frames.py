"""MRV308_Rebuild - malformed-frame robustness (test plan N-8, NET-04).

STATUS: written offline 2026-12-03, not run. Needs scapy + Npcap, admin rights.
Aimed ONLY at the board: boardlib.check_target() refuses any address that is not a private
LAN address answering ARP with a locally administered unicast MAC, and every frame is sent
at layer 2 to that MAC.

For each class, --per-class frames are sent and these are recorded:
  * /api/ctr deltas: the counter named in EXPECT must grow by at least the number sent;
    other classes are report-only, because which counter catches them depends on where the
    verilog-ethernet parser drops them;
  * reachability afterwards: an ICMP echo and GET /api/s;
  * a background "other client": a keep-alive HTTP session polling /api/s every second for
    the whole run. Any failure there fails the test ("no other client loses its session").
SYN flood: SYNs to port 80 from this PC's own address and random source ports, at
--flood-pps for --flood-s seconds (defaults 10 kpps, 10 s). The achieved rate is reported:
Python on Windows may not reach 10 kpps, in which case the shortfall is stated rather than
the test claimed.

  python fuzz_frames.py --board 192.168.1.57 --iface "Ethernet"
"""
import argparse
import http.client
import json
import random
import threading
import time

from boardlib import check_target, counters, ctr_delta, evidence, write_json

# Classes whose drop counter is unambiguous; the sum of the listed counters must grow by at
# least the number sent (a bad IHL also breaks the header checksum, so either may catch it).
# tcp_rst is not used: whether it counts received or sent resets is not settled.
EXPECT = {"ip_bad_csum": ("ip_bad_csum",), "ip_ihl_small": ("ip_bad_hdr", "ip_bad_csum"),
          "ip_ihl_large": ("ip_bad_hdr", "ip_bad_csum"), "ip_len_too_long": ("ip_bad_hdr",),
          "tcp_bad_csum": ("tcp_bad",), "tcp_doff_bad": ("tcp_bad",)}
CLOSED_UDP = 9                     # discard port: not the NTP mailbox port 50123 or iperf3 5201


class OtherClient(threading.Thread):
    def __init__(self, board):
        super().__init__(daemon=True)
        self.board, self.stop, self.ok, self.fail, self.worst_ms = board, threading.Event(), 0, [], 0

    def run(self):
        c = http.client.HTTPConnection(self.board, 80, timeout=3)
        while not self.stop.is_set():
            t0 = time.monotonic()
            try:
                c.request("GET", "/api/s")
                r = c.getresponse()
                r.read()
                if r.status != 200:
                    raise RuntimeError(f"HTTP {r.status}")
                self.ok += 1
                self.worst_ms = max(self.worst_ms, (time.monotonic() - t0) * 1000)
            except Exception as e:                        # noqa: BLE001 - every failure is the result
                self.fail.append({"t": time.time(), "error": repr(e)})
                c.close()
                c = http.client.HTTPConnection(self.board, 80, timeout=3)
            self.stop.wait(1.0)
        c.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--board", required=True)
    ap.add_argument("--iface", required=True)
    ap.add_argument("--per-class", type=int, default=50)
    ap.add_argument("--flood-pps", type=int, default=10000)
    ap.add_argument("--flood-s", type=float, default=10)
    ap.add_argument("--allow-any-mac", action="store_true")
    a = ap.parse_args()
    if a.flood_pps > 10000 or a.flood_s > 10:
        raise SystemExit("flood limited to the test plan's 10 kpps for 10 s")
    from scapy.all import ICMP, IP, TCP, UDP, Ether, Raw, conf, get_if_addr, get_if_hwaddr, sr1

    mac = check_target(a.board, a.iface, a.allow_any_mac)
    conf.iface = a.iface
    me, my_mac = get_if_addr(a.iface), get_if_hwaddr(a.iface)
    sock = conf.L2socket(iface=a.iface)
    eth = Ether(dst=mac, src=my_mac)

    def ip_bytes(pkt):
        return bytearray(bytes(pkt))

    def with_ip_fix(b, fn):
        b = bytearray(b)
        fn(b)
        return bytes(b)

    def ihl(b, v):
        b[0] = (b[0] & 0xF0) | v

    def classes():
        icmp = IP(src=me, dst=a.board) / ICMP(id=0x4D52, seq=1) / Raw(b"x" * 32)
        tcp = IP(src=me, dst=a.board) / TCP(sport=40000, dport=80, flags="S", seq=1234)
        udp = IP(src=me, dst=a.board) / UDP(sport=40001, dport=CLOSED_UDP) / Raw(b"y" * 16)
        yield "ip_bad_csum", lambda: with_ip_fix(ip_bytes(icmp), lambda b: b.__setitem__(10, b[10] ^ 0xFF))
        yield "ip_ihl_small", lambda: with_ip_fix(ip_bytes(icmp), lambda b: ihl(b, 4))
        yield "ip_ihl_large", lambda: with_ip_fix(ip_bytes(icmp), lambda b: ihl(b, 15))
        yield "ip_len_too_long", lambda: bytes(IP(src=me, dst=a.board, len=1400) / ICMP() / Raw(b"z" * 20))
        yield "ip_truncated_header", lambda: bytes(icmp)[:12]
        yield "ip_fragment_first", lambda: bytes(IP(src=me, dst=a.board, flags="MF", id=777) / ICMP() / Raw(b"f" * 64))
        yield "ip_fragment_offset", lambda: bytes(IP(src=me, dst=a.board, frag=100, id=778) / Raw(b"g" * 64))
        yield "icmp_bad_csum", lambda: bytes(IP(src=me, dst=a.board) / ICMP(chksum=0x1234) / Raw(b"x" * 32))
        yield "icmp_truncated", lambda: bytes(IP(src=me, dst=a.board) / ICMP())[:22]
        yield "udp_bad_csum", lambda: bytes(IP(src=me, dst=a.board) / UDP(sport=40001, dport=CLOSED_UDP, chksum=0x1234) / Raw(b"y" * 16))
        yield "udp_len_too_long", lambda: bytes(IP(src=me, dst=a.board) / UDP(sport=40001, dport=CLOSED_UDP, len=500) / Raw(b"y" * 16))
        yield "udp_closed_port", lambda: bytes(udp)
        yield "tcp_bad_csum", lambda: bytes(IP(src=me, dst=a.board) / TCP(sport=random.randint(40000, 60000), dport=80, flags="S", chksum=0x1234))
        yield "tcp_doff_bad", lambda: bytes(IP(src=me, dst=a.board) / TCP(sport=random.randint(40000, 60000), dport=80, flags="S", dataofs=15))
        yield "tcp_truncated", lambda: bytes(tcp)[:30]
        yield "tcp_closed_port", lambda: bytes(IP(src=me, dst=a.board) / TCP(sport=random.randint(40000, 60000), dport=81, flags="S", seq=99))

    def reachable():
        r = sr1(IP(dst=a.board) / ICMP(id=0x4D53), timeout=2, verbose=0)
        try:
            c = http.client.HTTPConnection(a.board, 80, timeout=3)
            c.request("GET", "/api/s")
            h = c.getresponse().status
            c.close()
        except OSError:
            h = None
        return {"icmp_echo": r is not None, "http": h}

    other = OtherClient(a.board)
    other.start()
    time.sleep(2)
    results = []
    for name, make in classes():
        c0 = counters(a.board)
        for _ in range(a.per_class):
            sock.send(bytes(eth) + make())
            time.sleep(0.002)
        time.sleep(1.5)
        d = ctr_delta(c0, counters(a.board))
        reach = reachable()
        exp = EXPECT.get(name)
        ok = reach["icmp_echo"] and reach["http"] == 200 and (exp is None or sum(d.get(k, 0) for k in exp) >= a.per_class)
        r = {"class": name, "sent": a.per_class, "expected_counter": exp, "expected_min": a.per_class if exp else None,
             "deltas": {k: v for k, v in d.items() if v and k not in ("rx_bytes", "tx_bytes", "slow_busy_cyc")},
             "reachable": reach, "pass": ok}
        results.append(r)
        print(json.dumps(r), flush=True)

    # SYN flood from this PC's address, random source ports
    c0 = counters(a.board)
    # pre-built distinct SYNs (different source ports and sequence numbers): a flood of new
    # connection attempts, not retransmissions of one 4-tuple
    frames = [bytes(eth / IP(src=me, dst=a.board, id=i) / TCP(sport=1024 + i, dport=80, flags="S", seq=random.getrandbits(32)))
              for i in range(8192)]
    n, t0, gap = 0, time.perf_counter(), 1.0 / a.flood_pps
    nxt = t0
    while time.perf_counter() - t0 < a.flood_s:
        sock.send(frames[n % len(frames)])
        n += 1
        nxt += gap
        while time.perf_counter() < nxt:
            pass
    dur = time.perf_counter() - t0
    time.sleep(3)
    d = ctr_delta(c0, counters(a.board))
    reach = reachable()
    flood = {"class": "syn_flood", "sent": n, "seconds": round(dur, 2), "achieved_pps": round(n / dur),
             "target_pps": a.flood_pps, "rate_reached": n / dur >= 0.95 * a.flood_pps,
             "deltas": {k: v for k, v in d.items() if v and k not in ("rx_bytes", "tx_bytes", "slow_busy_cyc")},
             "reachable": reach, "pass": reach["icmp_echo"] and reach["http"] == 200}
    results.append(flood)
    print(json.dumps(flood), flush=True)

    time.sleep(3)
    other.stop.set()
    other.join(5)
    bg = {"requests_ok": other.ok, "failures": other.fail, "worst_latency_ms": round(other.worst_ms)}
    ok = all(r["pass"] for r in results) and not other.fail
    write_json(evidence("fuzz.json"), {"board": a.board, "board_mac": mac, "results": results, "other_client": bg, "pass": ok,
               "note": "classes without expected_counter are report-only; check their deltas against the RTL drop points"})
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
