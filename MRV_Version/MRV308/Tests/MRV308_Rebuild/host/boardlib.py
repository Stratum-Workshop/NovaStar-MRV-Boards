"""MRV308_Rebuild - shared helpers for the host test scripts. STATUS: written offline, not run.

Raw-frame scripts (dhcp_sniff, frame_count, fuzz_frames, ntp_spoof) need scapy and, on
Windows, Npcap. They only ever address the board, and check_target() refuses anything that
is not a private IPv4 address answering ARP with a locally administered unicast MAC (the
UID-derived MAC of docs/02 §7), so a typo cannot aim a flood at another host.
"""
import datetime
import ipaddress
import json
import pathlib
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent.parent


def utc_iso():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def stamp():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")


def evidence(name):
    p = ROOT / "evidence" / name
    p.parent.mkdir(parents=True, exist_ok=True)
    return p


def get_json(board, path, timeout=5):
    with urllib.request.urlopen(f"http://{board}{path}", timeout=timeout) as r:
        return json.load(r)


def counters(board):
    """64-bit totals from /api/ctr (byte basis: dst MAC through FCS)."""
    return get_json(board, "/api/ctr")


def ctr_delta(a, b):
    return {k: b[k] - a[k] for k in b if isinstance(b.get(k), int) and k not in ("t", "disc") and isinstance(a.get(k), int)}


def check_target(board, iface=None, allow_any_mac=False):
    """Return the board's MAC after the safety checks; exit otherwise."""
    ip = ipaddress.IPv4Address(board)
    if not ip.is_private or ip.is_loopback or ip.is_multicast or ip.is_link_local or str(ip).endswith(".255"):
        raise SystemExit(f"{board}: refusing, not a private unicast LAN address")
    from scapy.all import conf, getmacbyip
    if iface:
        conf.iface = iface
    mac = getmacbyip(board)
    if not mac:
        raise SystemExit(f"{board}: no ARP answer - is the board up on this LAN segment?")
    first = int(mac.split(":")[0], 16)
    if first & 1:
        raise SystemExit(f"{board} resolves to multicast MAC {mac}: refusing")
    if not (first & 2) and not allow_any_mac:
        raise SystemExit(f"{board} resolves to {mac}, not a locally administered MAC like the board's "
                         "UID-derived one; pass --allow-any-mac only if this really is the board")
    try:
        api_mac = get_json(board, "/api/id", timeout=3).get("mac")
        if api_mac and api_mac.lower() != mac.lower():
            raise SystemExit(f"ARP says {mac} but the board reports {api_mac}: refusing")
    except (OSError, ValueError):
        pass                                   # firmware or HTTP not up yet (e.g. bridge bring-up)
    return mac


def write_json(path, obj):
    path.write_text(json.dumps(obj, indent=1, default=str), encoding="utf-8")
    print("evidence:", path)
