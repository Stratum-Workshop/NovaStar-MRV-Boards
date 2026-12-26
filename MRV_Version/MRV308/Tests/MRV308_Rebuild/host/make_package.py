"""MRV308_Rebuild - build a GD32 application package the FACTORY bootloader accepts.

STATUS: written offline 2026-12-03, not run.

Layout reconstructed from the resident bootloader (analysis/MCU_resident_bootloader_analysis.json):
  0x08000C00  256-byte package header (first u32 LE = payload length)
  0x08000D00  application (vector table first)
  0x0800F800  marker 0x0F1E2D3C
  0x0800F804  checksum word: (0x5555 + sum(header + payload bytes)) & 0xFFFF
  0x0800FFFC  marker 0x4B5A6978
The bootloader region 0x08000000-0x08000BFF is NOT part of the output and must never be
programmed. The tool refuses to run unless the factory dump reproduces the factory
checksum (0xD727) with the same algorithm, so a misunderstanding of the format is caught
before anything is written to the board.

  python make_package.py --app build/app.bin \
      --dump ../../Investigation_2026-12-02/dumps/mcu_pico_swd/GD32F330G8U6_internal_flash_08000000_64KiB_read1.bin \
      --version MRV308_Rebuild_MCU_0.1 --out build/mrv308_rebuild_mcu

Outputs <out>.bin (image for address 0x08000C00, 0xF400 bytes) and <out>.hex (Intel HEX).
"""
import argparse
import hashlib
import struct
import sys

BASE = 0x08000000
PKG = 0x0C00              # package start offset inside internal flash
APP = 0x0D00
MARK1, CSUM, MARK2 = 0xF800, 0xF804, 0xFFFC
END = 0x10000
APP_MAX = MARK1 - APP     # 0xEB00 bytes
FACTORY_CSUM = 0xD727


def checksum(header: bytes, payload: bytes) -> int:
    return (0x5555 + sum(header) + sum(payload)) & 0xFFFF


def intel_hex(data: bytes, addr: int) -> str:
    out = []
    upper = None
    for off in range(0, len(data), 16):
        a = addr + off
        if (a >> 16) != upper:
            upper = a >> 16
            rec = bytes([2, 0, 0, 4, upper >> 8, upper & 255])
            out.append(":" + rec.hex().upper() + "%02X" % ((-sum(rec)) & 255))
        chunk = data[off:off + 16]
        rec = bytes([len(chunk), (a >> 8) & 255, a & 255, 0]) + chunk
        out.append(":" + rec.hex().upper() + "%02X" % ((-sum(rec)) & 255))
    out.append(":00000001FF")
    return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--app", required=True)
    ap.add_argument("--dump", required=True, help="verified 64 KiB internal flash dump (factory)")
    ap.add_argument("--version", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()

    dump = open(a.dump, "rb").read()
    if len(dump) != 0x10000:
        sys.exit("dump must be exactly 64 KiB")

    # ---- self-test against the factory image
    f_hdr = dump[PKG:APP]
    f_len = struct.unpack_from("<I", f_hdr, 0)[0]
    f_payload = dump[APP:APP + f_len]
    f_mark1, f_word = struct.unpack_from("<II", dump, MARK1)
    f_mark2 = struct.unpack_from("<I", dump, MARK2)[0]
    if (f_mark1, f_mark2) != (0x0F1E2D3C, 0x4B5A6978):
        sys.exit("factory markers not found: format not as reconstructed - stop")
    if checksum(f_hdr, f_payload) != FACTORY_CSUM or (f_word & 0xFFFF) != FACTORY_CSUM:
        sys.exit("checksum algorithm does not reproduce the factory value 0xD727 - stop")
    print(f"self-test ok: factory payload {f_len} bytes, checksum word 0x{f_word:08X}")

    # ---- our package
    app = open(a.app, "rb").read()
    if len(app) > APP_MAX:
        sys.exit(f"application {len(app)} bytes > slot {APP_MAX} bytes")
    sp, reset = struct.unpack_from("<II", app, 0)
    if not (0x20000000 < sp <= 0x20002000) or not (BASE + APP < reset < BASE + MARK1) or not (reset & 1):
        sys.exit(f"vector table looks wrong: SP=0x{sp:08X} reset=0x{reset:08X}")

    # Header: start from the factory header, change only the length and the version text.
    # VERIFY with the bootloader disassembly that no other header field is checked.
    hdr = bytearray(f_hdr)
    struct.pack_into("<I", hdr, 0, len(app))
    old = bytes(hdr[8:8 + 40])
    vlen = old.find(b"\0") if b"\0" in old else 40
    vtext = a.version.encode("ascii")[:max(vlen, 1)]
    pad = old[vlen:vlen + 1] if vlen < 40 else b"\0"
    hdr[8:8 + vlen] = vtext.ljust(vlen, pad or b"\0")

    img = bytearray(b"\xFF" * (END - PKG))
    img[0:256] = hdr
    img[APP - PKG:APP - PKG + len(app)] = app
    cs = checksum(bytes(hdr), app)
    word = (f_word & 0xFFFF0000) | cs          # keep the factory upper half of the word
    struct.pack_into("<I", img, MARK1 - PKG, 0x0F1E2D3C)
    struct.pack_into("<I", img, CSUM - PKG, word)
    struct.pack_into("<I", img, MARK2 - PKG, 0x4B5A6978)

    open(a.out + ".bin", "wb").write(img)
    open(a.out + ".hex", "w").write(intel_hex(bytes(img), BASE + PKG))
    print(f"package: app {len(app)} bytes, checksum 0x{cs:04X}, image {len(img)} bytes at 0x{BASE + PKG:08X}")
    print("sha256", hashlib.sha256(img).hexdigest())
    print("Program ONLY 0x08000C00-0x0800FFFF; never the bootloader pages or option bytes.")


if __name__ == "__main__":
    main()
