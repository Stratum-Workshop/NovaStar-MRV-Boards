"""MRV308_Rebuild - minimal NTP packet helpers shared by time_accuracy.py and ntp_spoof.py.
STATUS: written offline, not run. Standard library only."""
import socket
import struct
import time

NTP_UNIX = 2208988800


def to_ntp64(unix_s):
    sec = int(unix_s)
    return ((sec + NTP_UNIX) << 32) | int((unix_s - sec) * (1 << 32))


def from_ntp64(v):
    return (v >> 32) - NTP_UNIX + (v & 0xFFFFFFFF) / (1 << 32)


def packet(li=0, vn=4, mode=4, stratum=2, poll=6, precision=-20, root_delay=0.001, root_disp=0.001,
           refid=b"LOCL", ref=0, org=0, rec=0, xmt=0):
    return struct.pack("!BBbbII4sQQQQ", (li << 6) | (vn << 3) | mode, stratum, poll, precision,
                       int(root_delay * 65536), int(root_disp * 65536), refid[:4].ljust(4, b"\0"), ref, org, rec, xmt)


def parse(p):
    lvm, stratum, poll, prec, rd, rdisp, refid, ref, org, rec, xmt = struct.unpack("!BBbbII4sQQQQ", p[:48])
    return {"li": lvm >> 6, "vn": (lvm >> 3) & 7, "mode": lvm & 7, "stratum": stratum, "refid": refid,
            "root_delay": rd / 65536, "root_disp": rdisp / 65536, "org": org, "rec": rec, "xmt": xmt}


def query(server, timeout=2.0):
    """SNTP query: (offset_s, delay_s) of the local clock against server (RFC 4330)."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.settimeout(timeout)
        t1 = time.time()
        x = to_ntp64(t1)
        s.sendto(packet(mode=3, stratum=0, xmt=x), (server, 123))
        data, _ = s.recvfrom(512)
        t4 = time.time()
    r = parse(data)
    if r["mode"] != 4 or r["org"] != x or r["stratum"] == 0 or r["li"] == 3:
        raise ValueError(f"bad reply from {server}: {r}")
    t2, t3 = from_ntp64(r["rec"]), from_ntp64(r["xmt"])
    return ((t2 - t1) + (t3 - t4)) / 2, (t4 - t1) - (t3 - t2)
