"""MRV308_Rebuild - telemetry honesty check (WEB-05, MON-09; test plan W-7).

STATUS: written offline 2026-12-03, not run.

Fetches /api/meta, /api/s and /api/id and checks them against docs/03 §3.1:
  * every live analog value /api/s.sens.<k> is [value, raw, quality, calibration] and k
    has static metadata in /api/meta.sens (label, unit, source, averaging);
  * quality is one of ok|uncal|est|stale|fault|na and has a text in /api/meta.q;
  * fault/na -> value and raw are null (a fault never becomes an engineering value);
    na -> /api/meta gives the reason; a calibration id is named in /api/meta.cal;
  * every fixed N/A item in /api/meta.na carries a reason, and none appears in /api/s
    as a number;
  * rates and activity ratios carry a unit, source and definition in /api/meta;
  * wall time is null unless the NTP state is synced or holdover;
  * the sample is fresh: now - t <= 2 s (WEB-04), with t <= now;
  * static FPGA occupation is null (not reported) or within the device totals;
  * /api/s has no keys outside the documented schema (catches values added without
    metadata).

    python check_telemetry_schema.py --board 192.168.1.60 [--samples 30]
"""
import argparse
import json
import sys
import time
import urllib.request

QUALITIES = {"ok", "uncal", "est", "stale", "fault", "na"}
TIME_STATES = {"unsynced", "synced", "holdover", "stale", "denied"}
S_KEYS = {"t", "now", "disc", "time", "ip", "src", "link", "rate", "fpga", "mcu", "sens", "job"}


def get(board, path):
    with urllib.request.urlopen(f"http://{board}{path}", timeout=5) as r:
        return json.load(r)


def check_meta(m, err):
    for k, s in m["sens"].items():
        for f in ("label", "u", "src", "avg"):
            if f not in s:
                err.append(f"meta.sens.{k}: missing {f}")
    for k, v in m["na"].items():
        if not (isinstance(v, list) and len(v) == 3 and v[2]):
            err.append(f"meta.na.{k}: needs [label, unit, reason]")
    for k in ("rate", "fpga_busy", "mcu_busy", "stack"):
        for f in ("u", "src", "def"):
            if not m.get(k, {}).get(f):
                err.append(f"meta.{k}: missing {f}")
    for q in QUALITIES:
        if q not in m["q"]:
            err.append(f"meta.q: no text for {q}")
    for st in TIME_STATES:
        if st not in m["time_states"]:
            err.append(f"meta.time_states: no text for {st}")


def check_s(s, m, err):
    extra = set(s) - S_KEYS
    if extra:
        err.append(f"/api/s: undocumented keys {sorted(extra)}")
    if not s["t"] <= s["now"]:
        err.append("/api/s: t > now")
    elif (s["now"] - s["t"]) > 2_000_000:
        err.append(f"/api/s: sample age {(s['now'] - s['t']) / 1e6:.2f} s > 2 s")
    t = s["time"]
    if t["state"] not in TIME_STATES:
        err.append(f"time.state {t['state']!r}")
    # denied: a time synchronised before the kiss-of-death free-runs as holdover (docs/03 §3.1)
    if t["state"] not in ("synced", "holdover", "denied") and t.get("utc_us") is not None:
        err.append(f"time: utc_us given while state={t['state']}")
    if s["link"].get("q") != "ok" and any(s["link"].get(k) is not None for k in ("up", "mbps", "fdx")):
        err.append("link: PHY fault but link values reported")
    if s["link"].get("up") == 0 and (s["link"].get("mbps") is not None or s["link"].get("fdx") is not None):
        err.append("link: down but speed/duplex reported")
    for k in ("rate", "fpga"):
        if s[k].get("q") not in QUALITIES:
            err.append(f"{k}.q invalid: {s[k].get('q')!r}")
    for k, v in s["sens"].items():
        if k == "t":
            continue
        if k not in m["sens"]:
            err.append(f"sens.{k}: no metadata in /api/meta.sens")
            continue
        if not (isinstance(v, list) and len(v) == 4):
            err.append(f"sens.{k}: expected [value, raw, quality, calibration], got {v!r}")
            continue
        val, raw, q, cal = v
        if q not in QUALITIES:
            err.append(f"sens.{k}: invalid quality {q!r}")
        if q in ("fault", "na") and (val is not None or raw is not None):
            err.append(f"sens.{k}: quality {q} but value/raw not null: {v!r}")
        if q == "na" and not m["sens"][k].get("na"):
            err.append(f"sens.{k}: na without a reason in /api/meta")
        if q not in ("fault", "na") and val is None:
            err.append(f"sens.{k}: quality {q} but no value")
        if cal is not None and cal not in m["cal"]:
            err.append(f"sens.{k}: calibration id {cal!r} not described in /api/meta.cal")
    for k in m["na"]:
        if k in s["sens"]:
            err.append(f"sens.{k}: listed as N/A in /api/meta but present in /api/s")


def check_id(i, m, err):
    tot = m["totals"]
    for k in ("le", "ebr", "pll"):
        v = i["fpga"].get(k)
        if v is not None and not 0 < v <= tot[k]:
            err.append(f"id.fpga.{k}={v} outside 1..{tot[k]}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--board", required=True)
    ap.add_argument("--samples", type=int, default=10, help="/api/s samples, 1 s apart")
    a = ap.parse_args()
    err = []
    meta = get(a.board, "/api/meta")
    check_meta(meta, err)
    check_id(get(a.board, "/api/id"), meta, err)
    last_t = None
    for n in range(a.samples):
        s = get(a.board, "/api/s")
        e = []
        check_s(s, meta, e)
        err += [f"sample {n}: {x}" for x in e]
        if last_t is not None and s["t"] < last_t:
            err.append(f"sample {n}: snapshot time went backwards")
        last_t = s["t"]
        time.sleep(1)
    for e in err:
        print("FAIL", e)
    print("PASS" if not err else f"{len(err)} problem(s)")
    sys.exit(1 if err else 0)


if __name__ == "__main__":
    main()
