"""MRV308_Rebuild - displayed UTC accuracy against a reference (test plan T-2, TIME-04).

STATUS: written offline 2026-12-03, not run. Standard library only.

For each sample the PC timestamps a GET /api/s before (t_a) and after (t_b) and computes:
  board_utc = time.utc_us + (now - t)          board wall time when it rendered the reply
  pc_utc    = (t_a + t_b) / 2 + pc_offset      PC clock corrected against --ref (SNTP)
  error     = board_utc - pc_utc               with window uncertainty +-(t_b - t_a)/2
The PC offset against the reference server is re-measured every --ref-every seconds; its
round-trip delay / 2 is added to the stated uncertainty. Without --ref the PC clock is
taken as true, and the report says so.

Writes evidence/time_accuracy.csv (one row per sample) and a JSON summary: median error,
95th percentile of |error|, max, the uncertainty, and samples skipped because the board
was not synced. Target (T-2): |error| <= 1 s.

  python time_accuracy.py --board 192.168.1.57 --ref 192.168.1.10 --samples 1000
"""
import argparse
import csv
import json
import statistics
import time
import urllib.request

import ntplib_min
from boardlib import evidence, stamp, utc_iso, write_json


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--board", required=True)
    ap.add_argument("--ref", help="reference NTP server (the LAN server the board uses, or a better one)")
    ap.add_argument("--samples", type=int, default=1000)
    ap.add_argument("--interval", type=float, default=1.0)
    ap.add_argument("--ref-every", type=float, default=60)
    a = ap.parse_args()

    out = evidence("time_accuracy.csv")
    rows, skipped, pc_off, pc_delay, last_ref = [], 0, 0.0, 0.0, -1e9
    with open(out, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["i", "pc_utc_iso", "board_state", "board_utc_us", "pc_utc_us", "error_us", "window_half_us",
                    "pc_offset_us", "ref_delay_us", "board_unc_us", "board_age_s"])
        for i in range(a.samples):
            if a.ref and time.monotonic() - last_ref > a.ref_every:
                try:
                    pc_off, pc_delay = ntplib_min.query(a.ref)
                    last_ref = time.monotonic()
                except (OSError, ValueError) as e:
                    print("reference query failed:", e, flush=True)
            ta = time.time()
            try:
                with urllib.request.urlopen(f"http://{a.board}/api/s", timeout=3) as r:
                    j = json.load(r)
            except (OSError, ValueError) as e:
                print("board query failed:", e, flush=True)
                skipped += 1
                time.sleep(a.interval)
                continue
            tb = time.time()
            t = j["time"]
            if t.get("utc_us") is None:
                skipped += 1
                w.writerow([i, utc_iso(), t["state"], "", "", "", "", "", "", "", ""])
            else:
                board_us = t["utc_us"] + (j["now"] - j["t"])
                pc_us = ((ta + tb) / 2 + pc_off) * 1e6
                err = board_us - pc_us
                half = (tb - ta) / 2 * 1e6
                rows.append((err, half))
                w.writerow([i, utc_iso(), t["state"], board_us, round(pc_us), round(err), round(half),
                            round(pc_off * 1e6), round(pc_delay * 1e6), t.get("unc_us"), t.get("age_s")])
            if i % 50 == 0:
                print(f"{i}: state {t['state']}" + (f", error {rows[-1][0] / 1000:+.1f} ms" if rows else ""), flush=True)
            time.sleep(a.interval)

    if not rows:
        print("no synced samples")
        return 1
    errs = sorted(e for e, _ in rows)
    abs_sorted = sorted(abs(e) for e in errs)
    p95 = abs_sorted[min(len(abs_sorted) - 1, int(0.95 * len(abs_sorted)))]
    unc = statistics.median(h for _, h in rows) + pc_delay / 2 * 1e6
    summary = {"samples": a.samples, "synced_samples": len(rows), "skipped_or_unsynced": skipped,
               "median_error_ms": round(statistics.median(errs) / 1000, 3), "p95_abs_error_ms": round(p95 / 1000, 3),
               "max_abs_error_ms": round(abs_sorted[-1] / 1000, 3), "stated_uncertainty_ms": round(unc / 1000, 3),
               "reference": a.ref or "PC clock taken as true (no --ref)", "target": "|error| <= 1000 ms",
               "pass": abs_sorted[-1] <= 1e6 - unc}
    write_json(evidence(f"time_accuracy_{stamp()}.json"), summary)
    print(json.dumps(summary, indent=1))
    return 0 if summary["pass"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
