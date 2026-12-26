"""MRV308_Rebuild - pack web/index.html into the PART_WEB image (external Flash 0x306000).

STATUS: written offline 2026-12-03, not run (no Python on the design machine).

Image layout (read by fw/http.c, little-endian u32 words):
  +0   magic  0x3157524D  ("MRW1" in memory)
  +4   length of the gzip body in bytes   (1 .. 40*1024 - 12)
  +8   CRC-32C of the gzip body           (checked by the installer before switching)
  +12  gzip body, served as-is with Content-Encoding: gzip
The output is padded with 0xFF to a 4 KiB sector boundary. It is only ever written to
0x306000-0x30FFFF; this tool does not touch the board.

Checks before writing anything (WEB-01, WEB-05):
  * the page is self-contained: no absolute or protocol-relative URLs in src/href/url()/
    @import/fetch, so no Internet or external server is needed;
  * every /api/... path the page uses is one the firmware routes;
  * the gzip body fits the partition;
  * CRC-32C self-test ("123456789" -> 0xE3069283).

  python make_web.py --html ../web/index.html --out ../build/web_part.bin
"""
import argparse
import gzip
import io
import re
import struct
import sys

PART_WEB = 0x306000
PART_SIZE = 40 * 1024
MAGIC = 0x3157524D
ROUTES = {"/api/meta", "/api/s", "/api/id", "/api/ctr", "/api/job", "/api/job/stop",
          "/api/journal", "/api/journal/info", "/api/journal/rec", "/api/journal/ivl"}
PATH_MAX = 47                     # fw/http.c hslot_t.path[48]


def crc32c(data: bytes) -> int:
    crc = 0xFFFFFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)
    return crc ^ 0xFFFFFFFF


def check_page(text: str) -> list:
    errors = []
    external = [
        r'''(?:src|href|action)\s*=\s*["']?\s*(?:[a-z][a-z0-9+.-]*:)?//''',
        r'''url\(\s*["']?\s*(?:[a-z][a-z0-9+.-]*:)?//''',
        r'''@import''',
        r'''fetch\(\s*["'`](?:[a-z][a-z0-9+.-]*:)?//''',
        r'''new\s+(?:WebSocket|EventSource)\s*\(''',
    ]
    for pat in external:
        for m in re.finditer(pat, text, re.I):
            line = text.count("\n", 0, m.start()) + 1
            errors.append(f"line {line}: external reference: {m.group(0)!r}")
    for m in re.finditer(r"""['"`](/api/[a-z/]*)""", text):
        if m.group(1) not in ROUTES:
            line = text.count("\n", 0, m.start()) + 1
            errors.append(f"line {line}: {m.group(1)} is not routed by fw/http.c")
    # longest request the page builds: /api/journal?n=6&before=<u32>
    if len("/api/journal?n=6&before=4294967295") > PATH_MAX:
        errors.append("journal query exceeds the firmware path buffer")
    return errors


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--html", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()

    if crc32c(b"123456789") != 0xE3069283:
        print("CRC-32C self-test failed", file=sys.stderr)
        return 2

    raw = open(a.html, "rb").read()
    text = raw.decode("utf-8")
    errs = check_page(text)
    if errs:
        print("refusing to pack:\n  " + "\n  ".join(errs), file=sys.stderr)
        return 1

    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", compresslevel=9, mtime=0, filename="") as g:
        g.write(raw)                                   # mtime=0, no name: reproducible bytes
    body = buf.getvalue()
    if not 0 < len(body) <= PART_SIZE - 12:
        print(f"gzip body {len(body)} B does not fit {PART_SIZE - 12} B", file=sys.stderr)
        return 1
    assert gzip.decompress(body) == raw

    crc = crc32c(body)
    img = struct.pack("<III", MAGIC, len(body), crc) + body
    img += b"\xFF" * ((-len(img)) % 4096)
    with open(a.out, "wb") as f:
        f.write(img)
    print(f"{a.html}: {len(raw)} B -> gzip {len(body)} B ({100 * len(body) / len(raw):.0f} %), "
          f"CRC-32C 0x{crc:08X}, image {len(img)} B for 0x{PART_WEB:06X}-0x{PART_WEB + len(img) - 1:06X} "
          f"({100 * len(img) / PART_SIZE:.0f} % of PART_WEB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
