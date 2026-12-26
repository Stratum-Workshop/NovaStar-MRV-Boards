"""MRV308_Rebuild - host side of the Pico Flash writer (pico_writer/writer.c, "writer-1.1").

STATUS: written offline 2026-12-03, not run. Nothing here has touched the board.

Every persistent write follows the same path (docs/02 §5, R0-R3):
  1. A PLAN is built from the command line and the image file only: operation, target,
     address window, image SHA-256 and CRC-32. It is printed together with an approval
     token (the first 10 hex digits of the plan's SHA-256). Without --approve <token> the
     tool stops there, so each write needs its own explicit approval of exactly that plan;
     a token never fits a different image, address or operation, and it expires at the end of
     the UTC day it was issued (the date is part of the plan).
  2. The current contents of the window are read and saved (pre.bin) before anything is
     erased, so the previous state can be written back.
  3. The window is armed on the Pico with the CRC-32 it must have at the end. Only units
     (4 KiB sectors / 1 KiB pages) whose contents change are erased and programmed; every
     erase and program is read back by the Pico.
  4. 'F' makes the Pico recompute the CRC of the whole window from a full read-back; then
     the host reads the window again independently (post.bin) and compares byte for byte.
  5. Plan, token, log of every Pico line, pre/post images and the result are kept in
     evidence/flash_writer/<UTC>_<op>/.

Address limits are enforced twice: here, and as compiled-in constants in the Pico firmware
(external 0x300000-0x3FFFFF, GD32 0x08000C00-0x0800FFFF). The GD32 bootloader pages,
the option bytes and every factory area of the external Flash are unreachable.

Commands:
  info                                    Pico identity, session state, refused-write count
  hold-reset                              hold the GD32 in reset (then power-cycle the board,
                                          so the FPGA stays unconfigured for external access)
  read  --target x|m --addr A --len N --out F      read only, no approval needed
  r0-test [--part m|x|both]               R0: write + verify + erase a scratch page
                                          (GD32 0x0800F400, external 0x3FF000), both blank
                                          in the backups and outside every checked area
  write-ext  --image F --addr A           external partition write (0x300000-0x3FFFFF)
  erase-ext  --addr A --len N             same path with an all-FF image
  write-mcu  --package P --backup B       make_package.py output (0xF400 B at 0x08000C00)
  restore-mcu --backup B                  write the factory package back from the verified
                                          64 KiB dump (0x08000C00-0x0800FFFF only)
  all writing commands take [--approve TOKEN] [--keep-reset] [--port COMx]

  python flash_writer.py r0-test --part m                 # prints the plan and token
  python flash_writer.py r0-test --part m --approve 3f9c0a17b2
"""
import argparse
import datetime
import hashlib
import json
import pathlib
import struct
import sys
import time
import zlib

import make_package as mp

TOOL = "flash_writer.py 1.0"
FW_VERSION = "writer-1.1"
X_LO, X_HI, X_SECTOR, X_PAGE = 0x300000, 0x400000, 4096, 256
M_LO, M_HI, M_PAGE = 0x08000C00, 0x08010000, 1024
MCU_BACKUP_SHA256 = "6850a8268442c693662cfc095342ca658df075f386da4674c356c5189ad03c33"
R0_M, R0_X = 0x0800F400, 0x3FF000
CHUNK = 256
FINAL = {"?": {"flash_writer"}, "X": {"x_session"}, "M": {"m_session"}, "A": {"armed"},
         "E": {"x_erased", "m_erased"}, "W": {"x_programmed", "m_programmed"}, "R": {"read"},
         "C": {"crc"}, "F": {"final"}, "Z": {"ended", "m_ended"}, "H": {"nrst_held"}}
ROOT = pathlib.Path(__file__).resolve().parent.parent


class WriterError(RuntimeError):
    pass


# ------------------------------------------------------------------ Pico link
class Pico:
    def __init__(self, port, log_path):
        import serial
        from serial.tools.list_ports import comports
        if not port:
            # Right after `picotool load -x` the RAM image is still enumerating on USB: wait up to
            # 15 s for it (2026-12-04 audit, issue 7: the first call came before COM24 appeared).
            end = time.monotonic() + 15
            while True:
                ports = [p.device for p in comports() if p.vid == 0x2E8A and p.serial_number == "EEEEEEEEEEEEEEEE"]
                if len(ports) == 1 or time.monotonic() > end:
                    break
                time.sleep(0.5)
            if len(ports) != 1:
                raise WriterError(f"expected exactly one Pico (USB serial EEEEEEEEEEEEEEEE), found {ports} after 15 s")
            port = ports[0]
        self.s = serial.Serial(port, 115200, timeout=1)
        self.log = open(log_path, "a", encoding="utf-8")
        self.s.reset_input_buffer()

    def cmd(self, line, timeout=60):
        self.s.write((line + "\n").encode())
        self._log("tx", line if not line.startswith("W ") else line[:24] + "...")
        end = time.monotonic() + timeout
        final = FINAL[line[0]]
        while time.monotonic() < end:
            raw = self.s.readline()
            if not raw.strip():
                continue
            r = json.loads(raw)
            self._log("rx", r if r.get("kind") != "read" else {"kind": "read", "addr": r["addr"], "bytes": len(r["hex"]) // 2})
            if "error" in r or r.get("kind") in final:
                return r
        raise WriterError(f"timeout waiting for the answer to {line[:20]!r}")

    def must(self, line, timeout=60, **expect):
        r = self.cmd(line, timeout)
        if "error" in r or any(r.get(k) != v for k, v in expect.items()):
            raise WriterError(f"{line[:24]!r} -> {r}")
        return r

    def read(self, addr, n):
        out = bytearray()
        while len(out) < n:
            k = min(CHUNK, n - len(out))
            r = self.must(f"R {addr + len(out):08x} {k:x}")
            out += bytes.fromhex(r["hex"])
        return bytes(out)

    def _log(self, d, v):
        self.log.write(json.dumps({"utc": utc(), "dir": d, "v": v}) + "\n")
        self.log.flush()


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def stamp():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")


def today():
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d")


def sha(b):
    return hashlib.sha256(b).hexdigest()


# ------------------------------------------------------------------ plans and approval
def plan_token(plan):
    return hashlib.sha256(json.dumps(plan, sort_keys=True, separators=(",", ":")).encode()).hexdigest()[:10]


def approved(plan, given):
    tok = plan_token(plan)
    print(json.dumps(plan, indent=1))
    print(f"\napproval token for exactly this plan: {tok}")
    if given != tok:
        print("NOT EXECUTED. Review the plan above; to perform it, re-run the same command with "
              f"--approve {tok}" + ("" if not given else f"  (the given token {given!r} does not match this plan)"))
        return False
    return True


def window_plan(op, target, lo, image, extra=None):
    p = {"tool": TOOL, "firmware": FW_VERSION, "valid_on_utc_date": today(), "op": op, "target": {"x": "external GD25Q32", "m": "GD32 internal Flash"}[target],
         "window": [f"0x{lo:08X}", f"0x{lo + len(image) - 1:08X}"], "bytes": len(image),
         "image_sha256": sha(image), "image_crc32": f"{zlib.crc32(image):08x}",
         "never_touched": ("external 0x000000-0x2FFFFF (factory)" if target == "x"
                           else "0x08000000-0x08000BFF (bootloader), option bytes")}
    if extra:
        p.update(extra)
    return p


def check_window(target, lo, n):
    unit = X_SECTOR if target == "x" else M_PAGE
    lo_ok, hi_ok = (X_LO, X_HI) if target == "x" else (M_LO, M_HI)
    if lo % unit or n % unit or n == 0 or lo < lo_ok or lo + n > hi_ok:
        raise WriterError(f"window 0x{lo:X}+0x{n:X} is not {unit}-aligned inside 0x{lo_ok:X}-0x{hi_ok - 1:X}")


# ------------------------------------------------------------------ session helpers
def begin(p, target):
    info = p.must("?")
    if info.get("version") != FW_VERSION:
        raise WriterError(f"Pico runs {info.get('version')!r}, expected {FW_VERSION}")
    if info.get("session") != "none":
        p.cmd("Z1")
    r = p.must("X" if target == "x" else "M", timeout=30, ok=True)
    print(f"session {target}: {r}")
    return r


def end(p, target, keep_reset):
    r = p.cmd("Z1" if keep_reset else "Z")
    print(f"session ended: {r}")


def write_window(p, target, lo, image, ev):
    """Erase/program only the units that change; Pico arms, verifies, finalises."""
    unit = X_SECTOR if target == "x" else M_PAGE
    n = len(image)
    check_window(target, lo, n)
    pre = p.read(lo, n)
    (ev / "pre.bin").write_bytes(pre)
    print(f"pre-image saved: {ev / 'pre.bin'} sha256 {sha(pre)}")
    if pre == image:
        print("window already holds the image: nothing written")
        return {"changed_units": 0, "identical": True}
    p.must(f"A {target} {lo:08x} {n:08x} {zlib.crc32(image):08x}")
    changed = 0
    for off in range(0, n, unit):
        old, new = pre[off:off + unit], image[off:off + unit]
        if old == new:
            continue
        changed += 1
        if old != b"\xFF" * unit:
            p.must(f"E {lo + off:08x}", timeout=10, done=True, blank=True)
        for c in range(0, unit, CHUNK):
            chunk = new[c:c + CHUNK]
            if chunk == b"\xFF" * len(chunk):
                continue
            p.must(f"W {lo + off + c:08x} {chunk.hex()}", timeout=20, verified=True)
        print(f"  unit 0x{lo + off:08X} written ({changed})", flush=True)
    p.must("F", timeout=120, match=True)
    post = p.read(lo, n)
    (ev / "post.bin").write_bytes(post)
    if post != image:
        bad = next(i for i in range(n) if post[i] != image[i])
        raise WriterError(f"independent read-back differs at 0x{lo + bad:08X}")
    print(f"verified: Pico CRC and independent read-back match ({n} bytes, {changed} units changed)")
    return {"changed_units": changed, "identical": False, "post_sha256": sha(post)}


def run_write(args, op, target, lo, image, extra=None):
    plan = window_plan(op, target, lo, image, extra)
    if not approved(plan, args.approve):
        return 3
    ev = ROOT / "evidence" / "flash_writer" / (stamp() + "_" + op)
    ev.mkdir(parents=True, exist_ok=True)
    (ev / "plan.json").write_text(json.dumps({"plan": plan, "token": plan_token(plan), "approved_utc": utc()}, indent=1))
    p = Pico(args.port, ev / "log.jsonl")
    result = {"ok": False}
    try:
        begin(p, target)
        result = write_window(p, target, lo, image, ev)
        result["ok"] = True
    except Exception as e:
        result["error"] = str(e)
        print("FAILED:", e, file=sys.stderr)
        print("The pre-image is in", ev / "pre.bin", "- the window may be partly written.", file=sys.stderr)
    finally:
        end(p, target, args.keep_reset or not result["ok"])
        (ev / "result.json").write_text(json.dumps(result, indent=1))
    print("evidence:", ev)
    return 0 if result["ok"] else 1


# ------------------------------------------------------------------ image checks
def load_backup(path):
    b = pathlib.Path(path).read_bytes()
    if len(b) != 0x10000 or sha(b) != MCU_BACKUP_SHA256:
        raise WriterError(f"{path} is not the verified 64 KiB GD32 dump (SHA-256 {MCU_BACKUP_SHA256})")
    return b


def check_package(img):
    """The image for 0x08000C00-0x0800FFFF must pass the factory bootloader's own check,
    otherwise the bootloader would quietly restore the factory package from 0x101000."""
    if len(img) != mp.END - mp.PKG:
        raise WriterError(f"package must be exactly 0x{mp.END - mp.PKG:X} bytes")
    hdr = img[:256]
    n = struct.unpack_from("<I", hdr, 0)[0]
    if not 0 < n <= mp.APP_MAX:
        raise WriterError(f"header length {n} out of range")
    payload = img[mp.APP - mp.PKG: mp.APP - mp.PKG + n]
    m1, word = struct.unpack_from("<II", img, mp.MARK1 - mp.PKG)
    m2 = struct.unpack_from("<I", img, mp.MARK2 - mp.PKG)[0]
    if (m1, m2) != (0x0F1E2D3C, 0x4B5A6978):
        raise WriterError("package markers missing")
    if mp.checksum(hdr, payload) != (word & 0xFFFF):
        raise WriterError("package checksum does not match: the bootloader would reject it")
    sp, rv = struct.unpack_from("<II", payload, 0)
    if not (0x20000000 < sp <= 0x20002000 and mp.BASE + mp.APP < rv < mp.BASE + mp.MARK1 and rv & 1):
        raise WriterError(f"vector table implausible: SP 0x{sp:08X} reset 0x{rv:08X}")
    return n


def r0_pattern(n, salt):
    out = bytearray()
    i = 0
    while len(out) < n:
        out += hashlib.sha256(f"MRV308 R0 {salt} {i}".encode()).digest()
        i += 1
    return bytes(out[:n])


# ------------------------------------------------------------------ commands
def cmd_r0(args):
    parts = ["m", "x"] if args.part == "both" else [args.part]
    plan = {"tool": TOOL, "firmware": FW_VERSION, "valid_on_utc_date": today(), "op": "r0-test", "steps": []}
    for t in parts:
        lo, n = (R0_M, M_PAGE) if t == "m" else (R0_X, X_SECTOR)
        pat = r0_pattern(n, t)
        plan["steps"].append({"target": t, "window": [f"0x{lo:08X}", f"0x{lo + n - 1:08X}"],
                              "precondition": "window is all 0xFF (as in the backups); otherwise stop",
                              "write_sha256": sha(pat), "then": "erase, verify all 0xFF (original state restored)"})
    if not approved(plan, args.approve):
        return 3
    ev = ROOT / "evidence" / "flash_writer" / (stamp() + "_r0")
    ev.mkdir(parents=True, exist_ok=True)
    (ev / "plan.json").write_text(json.dumps({"plan": plan, "token": plan_token(plan), "approved_utc": utc()}, indent=1))
    p = Pico(args.port, ev / "log.jsonl")
    results = []
    for t in parts:
        lo, n = (R0_M, M_PAGE) if t == "m" else (R0_X, X_SECTOR)
        pat, blank = r0_pattern(n, t), b"\xFF" * n
        res = {"target": t, "ok": False}
        try:
            begin(p, t)
            pre = p.read(lo, n)
            (ev / f"pre_{t}.bin").write_bytes(pre)
            if pre != blank:
                raise WriterError("scratch window is not blank: stop (state differs from the backup)")
            p.must(f"A {t} {lo:08x} {n:08x} {zlib.crc32(pat):08x}")
            for c in range(0, n, CHUNK):
                p.must(f"W {lo + c:08x} {pat[c:c + CHUNK].hex()}", timeout=20, verified=True)
            p.must("F", match=True)
            res["pattern_verified"] = p.read(lo, n) == pat
            p.must(f"A {t} {lo:08x} {n:08x} {zlib.crc32(blank):08x}")
            p.must(f"E {lo:08x}", timeout=10, done=True, blank=True)
            p.must("F", match=True)
            res["restored_blank"] = p.read(lo, n) == blank
            res["ok"] = res["pattern_verified"] and res["restored_blank"]
        except Exception as e:
            res["error"] = str(e)
            print("FAILED:", e, file=sys.stderr)
        finally:
            end(p, t, args.keep_reset or not res["ok"])
        results.append(res)
        print(json.dumps(res))
        if not res["ok"]:
            break
    (ev / "result.json").write_text(json.dumps(results, indent=1))
    print("evidence:", ev)
    return 0 if all(r["ok"] for r in results) and len(results) == len(parts) else 1


def cmd_read(args):
    ev = ROOT / "evidence" / "flash_writer"
    ev.mkdir(parents=True, exist_ok=True)
    p = Pico(args.port, ev / "read_log.jsonl")
    begin(p, args.target)
    try:
        data = p.read(args.addr, args.len)
    finally:
        end(p, args.target, args.keep_reset)
    pathlib.Path(args.out).write_bytes(data)
    print(f"{args.out}: {len(data)} bytes, sha256 {sha(data)}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=["info", "hold-reset", "read", "r0-test", "write-ext", "erase-ext", "write-mcu", "restore-mcu"])
    ap.add_argument("--port")
    ap.add_argument("--approve")
    ap.add_argument("--keep-reset", action="store_true", help="leave the GD32 held in reset afterwards")
    ap.add_argument("--target", choices=["x", "m"])
    ap.add_argument("--addr", type=lambda s: int(s, 0))
    ap.add_argument("--len", type=lambda s: int(s, 0))
    ap.add_argument("--out")
    ap.add_argument("--image")
    ap.add_argument("--package")
    ap.add_argument("--backup")
    ap.add_argument("--part", choices=["m", "x", "both"], default="both")
    a = ap.parse_args()

    if a.command == "info":
        log = ROOT / "evidence" / "flash_writer"
        log.mkdir(parents=True, exist_ok=True)
        print(json.dumps(Pico(a.port, log / "info_log.jsonl").must("?"), indent=1))
        return 0
    if a.command == "hold-reset":
        log = ROOT / "evidence" / "flash_writer"
        log.mkdir(parents=True, exist_ok=True)
        print(Pico(a.port, log / "info_log.jsonl").must("H", nrst_low=True))
        print("GD32 held in reset. Now power-cycle the MRV308 board (Pico stays on USB): the FPGA "
              "then stays unconfigured and releases the shared SPI bus. The next external-Flash "
              "session checks that the bus is undriven before using it.")
        return 0
    if a.command == "read":
        if a.target is None or a.addr is None or not a.len or not a.out:
            ap.error("read needs --target --addr --len --out")
        return cmd_read(a)
    if a.command == "r0-test":
        return cmd_r0(a)
    if a.command in ("write-ext", "erase-ext"):
        if a.addr is None:
            ap.error("--addr required")
        if a.command == "write-ext":
            img = pathlib.Path(a.image).read_bytes()
            pad = (-len(img)) % X_SECTOR
            extra = {"source": str(a.image), "padded_with_ff": pad}
            img += b"\xFF" * pad
        else:
            if not a.len:
                ap.error("--len required")
            img, extra = b"\xFF" * a.len, {"purpose": "erase (all 0xFF)"}
        check_window("x", a.addr, len(img))
        return run_write(a, a.command, "x", a.addr, img, extra)
    if a.command == "write-mcu":
        if not a.package or not a.backup:
            ap.error("write-mcu needs --package and --backup (the verified dump that restore-mcu would use)")
        load_backup(a.backup)
        img = pathlib.Path(a.package).read_bytes()
        n = check_package(img)
        return run_write(a, "write-mcu", "m", M_LO, img, {"source": str(a.package), "app_bytes": n,
                         "fallback": "if interrupted, the bootloader restores the factory package from external 0x101000"})
    if a.command == "restore-mcu":
        if not a.backup:
            ap.error("--backup required")
        b = load_backup(a.backup)
        img = b[M_LO - 0x08000000:]
        check_package(img)
        return run_write(a, "restore-mcu", "m", M_LO, img, {"source": str(a.backup), "backup_sha256": MCU_BACKUP_SHA256})
    return 2


if __name__ == "__main__":
    try:
        sys.exit(main())
    except WriterError as e:
        print("refused:", e, file=sys.stderr)
        sys.exit(1)
