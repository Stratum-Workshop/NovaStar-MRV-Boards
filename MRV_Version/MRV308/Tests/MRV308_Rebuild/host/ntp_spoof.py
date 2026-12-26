"""MRV308_Rebuild - SNTP client robustness against bad and spoofed replies (test plan T-3).

STATUS: written offline 2026-12-03, not run. Needs admin rights (UDP 123) and, for the
wrong-source case only, scapy + Npcap.

Setup: this PC must be the board's NTP server, through the configured server or DHCP
option 42. Stop the Windows time service first (`net stop w32time`) so this script can
bind UDP 123. The PC clock should itself be synchronised; that is the "true" time here.

For each request the board sends, the script answers with one bad scenario. Every bad
answer carries a time 1 hour ahead, so an accepted one would show as a +1 h step. Then:
  * it reads /api/s: time.cnt = [good, rejected, timeouts, last_err] must show one more
    rejection with the expected last_err code (names in /api/meta "sntp_errors"), and the
    board's UTC must still agree with the PC within --max-err-s;
  * for scenarios the client ignores while it keeps waiting (short, source, mode,
    version, origin), it then sends the genuine answer, so the board stays synced.
    Scenarios that end the wait (stratum, LI=3, zero transmit, delay, KoD) get no follow-up.
'unsolicited' is a well-formed reply sent while no request is in flight, so it counts as
origin. 'kod_deny' runs last: afterwards the board stops using this server (state
"denied") until its server changes or it reboots.

  python ntp_spoof.py --board 192.168.1.57 [--iface Ethernet] [--skip source]
"""
import argparse
import json
import socket
import time
import urllib.request

import ntplib_min as N
from boardlib import evidence, stamp, utc_iso, write_json

ERR = {"ok": 0, "short": 1, "source": 2, "mode": 3, "version": 4, "leap-alarm": 5, "stratum": 6, "origin": 7,
       "zero-tx": 8, "delay": 9, "kod-rate": 10, "kod-deny": 11}
# name, expected error, keeps the board waiting (-> follow up with the genuine answer)
SCENARIOS = [
    ("origin", "origin", True), ("mode3", "mode", True), ("version2", "version", True), ("short", "short", True),
    ("source", "source", True), ("unsolicited", "origin", None), ("stratum16", "stratum", False),
    ("li3", "leap-alarm", False), ("zero_tx", "zero-tx", False), ("delay", "delay", False),
    ("kod_rate", "kod-rate", False), ("kod_deny", "kod-deny", False)]
SPOOF_OFFSET = 3600.0


def api_time(board):
    with urllib.request.urlopen(f"http://{board}/api/s", timeout=3) as r:
        j = json.load(r)
    t = j["time"]
    utc = (t["utc_us"] + j["now"] - j["t"]) / 1e6 if t.get("utc_us") is not None else None
    return t, utc


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--board", required=True)
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--iface", help="needed for the 'source' scenario (raw send)")
    ap.add_argument("--spoof-src", default="192.0.2.123", help="foreign source address for 'source' (TEST-NET-1)")
    ap.add_argument("--wait-s", type=float, default=300, help="max wait for each board request")
    ap.add_argument("--max-err-s", type=float, default=2.0)
    ap.add_argument("--skip", default="", help="comma list of scenarios to skip")
    a = ap.parse_args()
    skip = set(filter(None, a.skip.split(",")))

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((a.bind, 123))

    def next_request():
        sock.settimeout(a.wait_s)
        while True:
            data, (ip, port) = sock.recvfrom(512)
            if ip == a.board and len(data) >= 48 and N.parse(data)["mode"] == 3:
                return N.parse(data), port, time.time()

    def genuine(req, port, t_rx):
        now = time.time()
        sock.sendto(N.packet(stratum=2, ref=N.to_ntp64(now - 10), org=req["xmt"], rec=N.to_ntp64(t_rx), xmt=N.to_ntp64(now)), (a.board, port))

    def bad(name, req, port, t_rx):
        now = time.time() + SPOOF_OFFSET
        rec, xmt, org = N.to_ntp64(t_rx + SPOOF_OFFSET), N.to_ntp64(now), req["xmt"]
        p = dict(stratum=2, ref=N.to_ntp64(now - 10), org=org, rec=rec, xmt=xmt)
        if name == "origin":
            p["org"] = org ^ 0x5A5A5A5A
        elif name == "mode3":
            p["mode"] = 3
        elif name == "version2":
            p["vn"] = 2
        elif name == "stratum16":
            p["stratum"] = 16
        elif name == "li3":
            p["li"] = 3
        elif name == "zero_tx":
            p["xmt"] = 0
        elif name == "delay":
            p["xmt"] = N.to_ntp64(t_rx + SPOOF_OFFSET - 5)        # transmit before receive: T3 < T2
        elif name in ("kod_rate", "kod_deny"):
            p.update(stratum=0, refid=b"RATE" if name == "kod_rate" else b"DENY")
        pkt = N.packet(**p)
        if name == "short":
            pkt = pkt[:40]
        if name == "source":
            from scapy.all import IP, UDP, Raw, send, conf
            if a.iface:
                conf.iface = a.iface
            send(IP(src=a.spoof_src, dst=a.board) / UDP(sport=123, dport=port) / Raw(pkt), verbose=0)
        else:
            sock.sendto(pkt, (a.board, port))

    log = []
    print("waiting for the board's first request (answering genuinely to get it synced) ...", flush=True)
    req, port, t_rx = next_request()
    genuine(req, port, t_rx)
    time.sleep(1)
    t0, utc0 = api_time(a.board)
    print("board time state:", t0["state"], "cnt", t0.get("cnt"), flush=True)
    if t0["state"] != "synced":
        print("board did not sync from this PC: check that it uses this PC as its NTP server")
        return 1

    for name, expect, follow_up in SCENARIOS:
        if name in skip:
            continue
        before, _ = api_time(a.board)
        if follow_up is None:                                       # unsolicited: no request in flight now
            sock.sendto(N.packet(stratum=2, org=N.to_ntp64(time.time()), rec=N.to_ntp64(time.time() + SPOOF_OFFSET),
                                 xmt=N.to_ntp64(time.time() + SPOOF_OFFSET)), (a.board, port))
        else:
            print(f"--- {name}: waiting for a request ...", flush=True)
            try:
                req, port, t_rx = next_request()
            except socket.timeout:
                log.append({"scenario": name, "pass": False, "error": "no request from the board"})
                continue
            bad(name, req, port, t_rx)
        time.sleep(0.5)
        after, utc = api_time(a.board)
        if follow_up:
            genuine(req, port, t_rx)
        cb, ca = before.get("cnt", [0, 0, 0, 0]), after.get("cnt", [0, 0, 0, 0])
        err_s = None if utc is None else round(utc - time.time(), 3)
        ok = ca[1] == cb[1] + 1 and ca[3] == ERR[expect] and (utc is None or abs(err_s) <= a.max_err_s) \
             and ca[0] == cb[0] and after["state"] in ("synced", "holdover", "denied")
        if name == "kod_deny":
            ok = ok and after["state"] == "denied"
        rec = {"scenario": name, "utc": utc_iso(), "expected_err": expect, "cnt_before": cb, "cnt_after": ca,
               "state_after": after["state"], "board_minus_pc_s": err_s, "pass": ok}
        log.append(rec)
        print(json.dumps(rec), flush=True)
        time.sleep(1)

    ok = all(r["pass"] for r in log)
    write_json(evidence(f"ntp_spoof_{stamp()}.json"), {"board": a.board, "results": log, "pass": ok,
               "after_kod_deny": "board stops using this server until its server changes or it reboots"})
    print("PASS" if ok else "FAIL: " + ", ".join(r["scenario"] for r in log if not r["pass"]))
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
