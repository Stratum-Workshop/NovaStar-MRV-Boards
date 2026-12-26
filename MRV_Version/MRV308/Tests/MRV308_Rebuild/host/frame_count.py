"""MRV308_Rebuild - RX counter accuracy and byte basis (test plan M-1, MON-05).

STATUS: written offline 2026-12-03, not run. Needs scapy (+ Npcap), admin rights.

Sends exactly --count frames of each size in --sizes (on-wire size incl. FCS, 64..1518) to
the board's MAC with a local experimental EtherType (0x88B5), which the board receives and
counts but does not answer, and compares the /api/ctr deltas.

Background traffic (ARP, broadcasts, and this script's own /api/ctr requests) cannot be
avoided. Each size therefore gets a quiet window of the same length first, and the background
measured there is subtracted. The byte basis is then fitted across sizes, independently of
the background:
    bytes per sent frame = slope * size + intercept
The documented basis (dst MAC through FCS) means slope 1, intercept 0. Counting preamble+SFD
would show intercept 8; counting without FCS would show intercept -4.

  python frame_count.py --board 192.168.1.57 --iface "Ethernet" --count 2000
"""
import argparse
import json
import time

from boardlib import check_target, counters, ctr_delta, evidence, stamp, write_json

ETHERTYPE = 0x88B5


def window(board, seconds, send=None):
    c0 = counters(board)
    t0 = time.monotonic()
    if send:
        send()
    rest = seconds - (time.monotonic() - t0)
    if rest > 0:
        time.sleep(rest)
    c1 = counters(board)
    return ctr_delta(c0, c1), time.monotonic() - t0, c1.get("disc", 0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--board", required=True)
    ap.add_argument("--iface", required=True)
    ap.add_argument("--count", type=int, default=2000)
    ap.add_argument("--sizes", default="64,512,1518")
    ap.add_argument("--gap-us", type=int, default=200, help="spacing between sent frames")
    ap.add_argument("--settle", type=float, default=2.0)
    ap.add_argument("--allow-any-mac", action="store_true")
    a = ap.parse_args()
    from scapy.all import Ether, Raw, conf, get_if_hwaddr

    mac = check_target(a.board, a.iface, a.allow_any_mac)
    conf.iface = a.iface
    sock = conf.L2socket(iface=a.iface)
    src = get_if_hwaddr(a.iface)
    results = []
    for size in [int(s) for s in a.sizes.split(",")]:
        if not 64 <= size <= 1518:
            raise SystemExit("sizes are on-wire frame sizes incl. FCS: 64..1518")
        frame = bytes(Ether(dst=mac, src=src, type=ETHERTYPE) / Raw(bytes(size - 18)))   # +4 FCS added by the NIC

        def send(frame=frame):
            gap = a.gap_us / 1e6
            nxt = time.perf_counter()
            for _ in range(a.count):
                sock.send(frame)
                nxt += gap
                while time.perf_counter() < nxt:
                    pass

        span = a.count * a.gap_us / 1e6 + a.settle
        bg, bg_s, bg_disc = window(a.board, span)
        d, d_s, d_disc = window(a.board, span, send)
        scale = d_s / bg_s if bg_s else 1.0
        bgf, bgb = bg.get("rx_frames", 0) * scale, bg.get("rx_bytes", 0) * scale
        r = {"size": size, "sent": a.count, "window_s": round(d_s, 3),
             "rx_frames_delta": d.get("rx_frames"), "rx_bytes_delta": d.get("rx_bytes"),
             "background_frames": round(bgf, 1), "background_bytes": round(bgb, 1),
             "excess_frames": round(d.get("rx_frames", 0) - a.count - bgf, 1),
             "bytes_per_sent_frame": (d.get("rx_bytes", 0) - bgb) / a.count,
             "rx_fcs_delta": d.get("rx_fcs"), "rx_err_delta": d.get("rx_err"), "rx_fifo_drop_delta": d.get("rx_fifo_drop"),
             "discontinuity": bool(bg_disc or d_disc)}
        results.append(r)
        print(json.dumps(r), flush=True)

    fit = None
    if len(results) >= 2:
        xs = [r["size"] for r in results]
        ys = [r["bytes_per_sent_frame"] for r in results]
        mx, my = sum(xs) / len(xs), sum(ys) / len(ys)
        slope = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sum((x - mx) ** 2 for x in xs)
        fit = {"slope": round(slope, 4), "intercept_bytes": round(my - slope * mx, 2)}
    ok = (fit is not None and abs(fit["slope"] - 1) < 0.01 and abs(fit["intercept_bytes"]) < 2
          and all(abs(r["excess_frames"]) <= max(5, 0.002 * r["sent"]) and not r["rx_fcs_delta"] and not r["discontinuity"] for r in results))
    out = {"board": a.board, "board_mac": mac, "ethertype": f"0x{ETHERTYPE:04X}", "results": results, "byte_basis_fit": fit,
           "expected": "slope 1, intercept 0 (dst MAC through FCS); excess frames ~0 after background subtraction",
           "pass": ok}
    write_json(evidence(f"frame_count_{stamp()}.json"), out)
    print("PASS" if ok else "CHECK: see the per-size results and the fit")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
