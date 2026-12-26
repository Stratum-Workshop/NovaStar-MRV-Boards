"""MRV308_Rebuild - DHCP capture and classification (test plan N-1 .. N-5).

STATUS: written offline 2026-12-03, not run. Needs scapy (+ Npcap on Windows), admin rights.

Captures DHCP (UDP 67/68) on one interface for --seconds, keeps a pcap, and classifies every
message of the board (by client MAC when given):
  REQUEST kinds (RFC 2131 §4.3.2): SELECTING (option 54, ciaddr 0), INIT-REBOOT (option 50,
  no 54, ciaddr 0), RENEWING (ciaddr set, unicast), REBINDING (ciaddr set, broadcast).
Checks:
  N-1  every DISCOVER/REQUEST from the board carries option 12 == --expect-hostname
  N-2  renewals: RENEWING requests and their spacing vs the lease's T1
  N-3  REBINDING requests seen
  N-4  DISCOVER spacing (backoff 4 .. 64 s)
  N-5  INIT-REBOOT after link up (combine with replug times you note)
On a switched LAN the PC sees broadcasts only. Unicast RENEWING requests and unicast server
replies are visible only if the PC runs the DHCP server, or on a mirror port / hub.

  python dhcp_sniff.py --iface "Ethernet" --mac 02:aa:bb:cc:dd:ee --seconds 600
"""
import argparse
import json
import statistics
import time

from boardlib import evidence, stamp, utc_iso, write_json

TYPES = {1: "DISCOVER", 2: "OFFER", 3: "REQUEST", 4: "DECLINE", 5: "ACK", 6: "NAK", 7: "RELEASE", 8: "INFORM"}


def opts_of(dhcp):
    o = {}
    for item in dhcp.options:
        if isinstance(item, tuple) and len(item) >= 2:
            o[item[0]] = item[1] if len(item) == 2 else list(item[1:])
    return o


def text(v):
    return v.decode("ascii", "replace") if isinstance(v, (bytes, bytearray)) else v


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--iface", required=True)
    ap.add_argument("--mac", help="board MAC; without it every DHCP client is recorded")
    ap.add_argument("--seconds", type=int, default=600)
    ap.add_argument("--expect-hostname", default="MRV308_Rebuild")
    a = ap.parse_args()
    from scapy.all import BOOTP, DHCP, IP, UDP, sniff, wrpcap

    mac = a.mac.lower() if a.mac else None
    rows, t0 = [], time.time()

    def handle(p):
        if DHCP not in p or BOOTP not in p:
            return
        b, o = p[BOOTP], opts_of(p[DHCP])
        cmac = ":".join(f"{x:02x}" for x in bytes(b.chaddr)[:6])
        if mac and cmac != mac:
            return
        mt = TYPES.get(o.get("message-type"), str(o.get("message-type")))
        r = {"t": round(p.time - t0, 3), "utc": utc_iso(), "type": mt, "xid": f"{b.xid:08x}", "client": cmac,
             "src": p[IP].src, "dst": p[IP].dst, "ciaddr": b.ciaddr, "yiaddr": b.yiaddr,
             "hostname": text(o.get("hostname")), "requested": o.get("requested_addr"), "server_id": o.get("server_id"),
             "lease": o.get("lease_time"), "t1": o.get("renewal_time"), "t2": o.get("rebinding_time"),
             "prl": o.get("param_req_list"), "client_id": text(o.get("client_id"))}
        if mt == "REQUEST":
            ci = b.ciaddr != "0.0.0.0"
            r["kind"] = ("REBINDING" if p[IP].dst == "255.255.255.255" else "RENEWING") if ci else \
                        ("SELECTING" if r["server_id"] else "INIT-REBOOT" if r["requested"] else "UNKNOWN")
        rows.append(r)
        print(json.dumps(r), flush=True)

    print(f"capturing DHCP on {a.iface} for {a.seconds} s ...", flush=True)
    pk = sniff(iface=a.iface, filter="udp and (port 67 or port 68)", prn=handle, timeout=a.seconds, store=True)
    base = evidence(f"dhcp_{stamp()}")
    wrpcap(str(base) + ".pcap", pk)

    client_msgs = [r for r in rows if r["type"] in ("DISCOVER", "REQUEST")]
    bad_name = [r for r in client_msgs if r["hostname"] != a.expect_hostname]
    disc_t = [r["t"] for r in rows if r["type"] == "DISCOVER"]
    renew_t = [r["t"] for r in rows if r.get("kind") == "RENEWING"]
    acks = [r for r in rows if r["type"] == "ACK"]
    summary = {
        "counts": {k: sum(1 for r in rows if r["type"] == k) for k in TYPES.values()},
        "request_kinds": {k: sum(1 for r in rows if r.get("kind") == k) for k in ("SELECTING", "INIT-REBOOT", "RENEWING", "REBINDING", "UNKNOWN")},
        "N1_hostname_ok": bool(client_msgs) and not bad_name,
        "N1_messages_checked": len(client_msgs),
        "N1_wrong_or_missing_hostname": bad_name[:5],
        "N4_discover_intervals_s": [round(b - a_, 1) for a_, b in zip(disc_t, disc_t[1:])],
        "N2_renew_intervals_s": [round(b - a_, 1) for a_, b in zip(renew_t, renew_t[1:])],
        "lease_from_ack": acks[-1]["lease"] if acks else None,
        "t1_from_ack": acks[-1]["t1"] if acks else None,
        "addresses_acked": sorted({r["yiaddr"] for r in acks}),
        "note": "unicast renewals and server replies are only visible if this PC is the DHCP server or on a mirror port",
    }
    if len(disc_t) > 2:
        summary["N4_median_discover_interval_s"] = statistics.median(summary["N4_discover_intervals_s"])
    write_json(base.with_suffix(".json"), {"rows": rows, "summary": summary})
    print(json.dumps(summary, indent=1, default=str))
    return 0 if summary["N1_hostname_ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
