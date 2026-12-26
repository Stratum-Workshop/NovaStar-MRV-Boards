"""MRV308_Rebuild - build the external-Flash images for an FPGA install or update:
an FPGA slot image and the manifest page(s) that point the GD32 boot at it.

STATUS: written 2026-12-04; first run 2026-12-05 (Python 3.13 of the local Pico SDK) on the
factory .bit with synthetic build records: timing gate refuses / --diagnostic / release, and
--inspect-slot round trip; its header is the golden vector of fw/test/test_store.c S14. It only
writes files; the board is written by host/flash_writer.py, one approved plan per image.

Formats (docs/02 §2-§3; fw/store.h manifest_t; fw/fpga_load.c):
  slot image at 0x310000 (slot 0) or 0x350000 (slot 1), <= 256 KiB:
    +0x000  256-byte "MRS1" slot header (below; for audit and recovery, the GD32 does not
            need it)
    +0x100  the HqFPGA binary .bit (bitgen -bin), byte for byte. That is the factory format
            too: the factory payload at 0x1100 (182203 bytes) begins ff 00 "XIST ASCII
            Bitstream" (NUL-separated header lines; HqFPGA 3.0.5 uses LF, see parse_bit). The
            ASCII .bit (SVF input) is refused.
    The manifest's slot.offset points at +0x100 and slot.length is the .bit length, so
    fpga_load_ps() streams exactly the .bit and checks its CRC-32C.
  manifest copy A at 0x300000, B at 0x301000: 256 bytes, CRC-32C over bytes 0..251 at 252,
    highest valid sequence wins (fw/store.c pick()).

Two modes:
  first install (no --current): slot 0, state TRIAL, active 0, slot 1 EMPTY; both
    manifest copies written with sequence 1.
  update (--current = a read of 0x300000..0x301FFF): the newest valid copy is chosen the
    way fw/store.c does. The new image goes to the slot that is NOT active (an image is never
    written over the slot that is running), as TRIAL with boot_attempts 0, and becomes active.
    The old slot keeps its state, so a trial that never answers falls back to it. One
    manifest page is produced, for the copy the firmware itself would overwrite (the older
    or invalid one), with sequence + 1.

The GD32 boot (fw/main.c boot_fpga) tries the active slot if CONFIRMED or TRIAL with
attempts < 3, else the other slot only if CONFIRMED. It confirms a trial after DHCP bound
(or the static address of a static-only configuration) + one complete HTTP 2xx response +
10 min of uptime, and marks a slot FAILED when the CRC or the MAGIC/BUILD_ID check fails.

  python make_fpga_slot.py --bit ../build/out/<UTC>/mrv308_rebuild_bin.bit \
      --record ../build/out/<UTC>/build_record.json --phy-tx 0x0109 --phy-rx 0x0011 \
      [--current manifest_dump.bin] --outdir ../build/install_<UTC>
  python make_fpga_slot.py --inspect manifest_dump.bin        # decode a manifest read-back
  python make_fpga_slot.py --inspect-slot slot.bin            # decode a slot image / read-back

Timing gate (2026-12-05 audit 07, finding 3): a real install needs the record's
timing_accepted = true (run_build.ps1: routed, every domain's setup and hold slack >= 0, no
unconstrained clock, RGMII TX output delays constrained). "completed" alone is not enough.
Waivers (2026-12-06, build/timing_waivers.json): a record with timing_accepted_with_waivers =
true (met except waived hold paths) becomes a release slot only with --waiver-checked <id> for
every entry of timing_waivers_applied, i.e. after that waiver's board check (docs/05 B-RXH)
passed on this build; the header then carries the WAIVED flag (0x08).
--diagnostic installs a build that fails the gate; the slot header then says "diagnostic" and
/api/id reports fpga.img = "diag". The header also carries LE/EBR/PLL and the worst setup/hold
slack from the record (the FPGA's own static words are built as 0).

--phy-tx/--phy-rx are the full D08:11 / D08:15 register values that the volatile test
(checklist D4) validated for THIS build (NET-03); the GD32 writes them after the PHY reset.
For test R-4 (fallback from a non-booting trial image) use --test-image with any .bit
(e.g. the factory payload) and --build-id: the image passes the CRC but never answers
MAGIC "MRB1", so the boot marks it FAILED and uses the confirmed slot.
"""
import argparse
import datetime
import hashlib
import json
import pathlib
import struct
import sys

SLOT_BASE = (0x310000, 0x350000)
SLOT_SIZE = 0x40000
SLOT_HDR = 256
BIT_MAX = SLOT_SIZE - SLOT_HDR            # fw/fpga_load.c also refuses len > 0x40000
MAN_ADDR = (0x300000, 0x301000)
MANIFEST_MAGIC = 0x3142524D               # "MRB1" little-endian (fw/store.h)
SLOT_MAGIC = 0x3153524D                   # "MRS1"
LAYOUT_VERSION = 1
STATES = {0: "empty", 1: "written", 2: "trial", 3: "confirmed", 4: "failed"}
SLOT_EMPTY, SLOT_TRIAL, SLOT_CONFIRMED = 0, 2, 3
BIT_MAGIC = b"\xff\x00XIST ASCII Bitstream"

# manifest_t, packed little-endian: magic, sequence, layout_version, slot[2], active,
# reserved[127], crc32c. manifest_slot_t: offset, length, crc32c, sha256[32], build_id,
# phy_tx_delay, phy_rx_delay, state, boot_attempts, reserved[2] = 56 bytes.
SLOT_FMT = "<III32sIHHBB2s"
MAN_FMT = "<III" + "56s56s" + "B127sI"
assert struct.calcsize(SLOT_FMT) == 56 and struct.calcsize(MAN_FMT) == 256


def crc32c(data: bytes) -> int:
    c = 0xFFFFFFFF
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ (0x82F63B78 if c & 1 else 0)
    return c ^ 0xFFFFFFFF


# ------------------------------------------------------------------ .bit
def parse_bit(raw: bytes) -> dict:
    """The XIST binary .bit header: ff 00, then 'Key: value' text lines up to 'Bitstream CRC'.

    HqFPGA writes two .bit formats. `design.bitgen x.bit` alone gives the ASCII form
    ("XIST ASCII Bitstream\\r\\n" ... one character per configuration bit, ~2.6 MB): that is
    the input of xist_bit2svf, not a Flash image. `design.bitgen x.bit -bin` gives the binary
    form the factory loader streams (ff 00 header), which build/run_build.ps1 writes as
    mrv308_rebuild_bin.bit (2026-12-04 audit, issue 3).

    Measured 2026-12-04 on the DHCP reference design (128957 bytes): after the text header the
    -bin output is byte-compatible with the factory payload at 0x1100 (same preamble
    ff ff ff bd b3 ff ff 3b 00 00 00 e2 ..., Rows 1125 / Cols 2376 / Bits 2673000). The factory
    image separates the header lines with NUL, HqFPGA 3.0.5 with LF: both are accepted here.
    -compress produced identical bytes; -rbin is the same stream bit-reversed in every byte
    (not the factory order)."""
    if raw.startswith(b"XIST ASCII Bitstream"):
        raise SystemExit("this is HqFPGA's ASCII .bit (SVF input), not a Flash image: use the binary compressed "
                         "file from build/run_build.ps1 (mrv308_rebuild_bin.bit, design.bitgen -bin -compress)")
    if not raw.startswith(BIT_MAGIC):
        raise SystemExit("not an HqFPGA binary .bit file (no ff 00 'XIST ASCII Bitstream' preamble)")
    fields, pos = {}, 2
    for _ in range(32):
        ends = [e for e in (raw.find(b"\0", pos), raw.find(b"\n", pos)) if e >= 0]
        if not ends:
            raise SystemExit("truncated .bit header")
        end = min(ends)
        line = raw[pos:end].decode("ascii", "replace").rstrip("\r")
        pos = end + 1
        if ":" in line:
            k, v = line.split(":", 1)
            fields[k.strip()] = v.strip()
        if line.startswith("Bitstream CRC"):
            break
    return fields


# ------------------------------------------------------------------ manifest
def unpack_manifest(page: bytes) -> dict:
    magic, seq, layout, s0, s1, active, _res, crc = struct.unpack(MAN_FMT, page)
    slots = []
    for raw in (s0, s1):
        off, ln, c, sha, bid, tx, rx, st, att, _r = struct.unpack(SLOT_FMT, raw)
        slots.append({"offset": off, "length": ln, "crc32c": c, "sha256": sha.hex(), "build_id": bid,
                      "phy_tx_delay": tx, "phy_rx_delay": rx, "state": st, "boot_attempts": att})
    valid = magic == MANIFEST_MAGIC and crc == crc32c(page[:252])
    return {"valid": valid, "sequence": seq, "layout_version": layout, "active": active, "slot": slots}


def pack_manifest(m: dict) -> bytes:
    raw = []
    for s in m["slot"]:
        raw.append(struct.pack(SLOT_FMT, s["offset"], s["length"], s["crc32c"], bytes.fromhex(s["sha256"]),
                               s["build_id"], s["phy_tx_delay"], s["phy_rx_delay"], s["state"], s["boot_attempts"], b"\0\0"))
    body = struct.pack(MAN_FMT, MANIFEST_MAGIC, m["sequence"], LAYOUT_VERSION, raw[0], raw[1], m["active"], b"\0" * 127, 0)
    page = body[:252] + struct.pack("<I", crc32c(body[:252]))
    assert unpack_manifest(page)["valid"]
    return page


def pick(a: dict, b: dict):
    """fw/store.c pick(): newest valid copy; on equal sequence copy A. Returns (index, copy)."""
    if a["valid"] and b["valid"]:
        return (0, a) if ((a["sequence"] - b["sequence"]) & 0xFFFFFFFF) < 0x80000000 else (1, b)
    if a["valid"]:
        return 0, a
    if b["valid"]:
        return 1, b
    return None, None


def bootable(s: dict) -> bool:
    return s["state"] == SLOT_CONFIRMED or (s["state"] == SLOT_TRIAL and s["boot_attempts"] < 3)


def boot_choice(m: dict):
    """The slot fw/main.c boot_fpga() loads: the active one if CONFIRMED or a trial with
    attempts < 3, else the other one only if CONFIRMED (docs/02 §4 step 5)."""
    a = m["active"] & 1
    if bootable(m["slot"][a]):
        return a
    if m["slot"][1 - a]["state"] == SLOT_CONFIRMED:
        return 1 - a
    return None


def describe(m: dict) -> str:
    out = [f"  valid={m['valid']} sequence={m['sequence']} layout={m['layout_version']} active=slot {m['active']}"]
    for i, s in enumerate(m["slot"]):
        out.append(f"  slot {i}: {STATES.get(s['state'], s['state'])}, attempts {s['boot_attempts']}, offset 0x{s['offset']:06X}, "
                   f"{s['length']} B, crc32c 0x{s['crc32c']:08X}, build 0x{s['build_id']:08X}, "
                   f"phy tx 0x{s['phy_tx_delay']:04X} rx 0x{s['phy_rx_delay']:04X}")
    return "\n".join(out)


# ------------------------------------------------------------------ slot header
# magic, layout, slot, kind, bit length, bit CRC-32C, bit SHA-256, BUILD_ID, PHY tx/rx, design,
# stamp (offset 104:) LE, EBR, PLL, timing flags, reserved, worst setup / hold WNS in ps; then
# zero padding to 252 and CRC-32C. fw/store.c slot_info_read() reads kind, length, CRC and the
# 104.. block (test_store.c S14 golden header). Headers made before 2026-12-05 hold 0 there.
SLOT_HDR_FMT = "<IHBBI I32s I HH 24s 24s HBBBB ii"
assert struct.calcsize(SLOT_HDR_FMT) == 118
KIND_RELEASE, KIND_TEST, KIND_DIAG = 0, 1, 2
KIND_NAMES = {KIND_RELEASE: "release", KIND_TEST: "R-4 test image", KIND_DIAG: "diagnostic (timing not accepted)"}
T_ACCEPTED, T_INTERNAL, T_RGMII_IO, T_WAIVED = 0x01, 0x02, 0x04, 0x08


def clamp_i32(v):
    return max(-0x80000000, min(0x7FFFFFFF, int(v)))


def pack_slot_header(slot: int, bit: bytes, build_id: int, tx: int, rx: int, design: str, stamp: str, kind: int,
                     res: dict = None) -> bytes:
    res = res or {}
    h = struct.pack(SLOT_HDR_FMT, SLOT_MAGIC, LAYOUT_VERSION, slot, kind, len(bit), crc32c(bit),
                    hashlib.sha256(bit).digest(), build_id, tx, rx, design.encode("ascii", "replace")[:24].ljust(24, b"\0"),
                    stamp.encode("ascii")[:24].ljust(24, b"\0"),
                    min(int(res.get("le") or 0), 0xFFFF), min(int(res.get("ebr") or 0), 0xFF), min(int(res.get("pll") or 0), 0xFF),
                    int(res.get("timing") or 0) & 0xFF, 0,
                    clamp_i32(res.get("setup_wns_ps") or 0), clamp_i32(res.get("hold_wns_ps") or 0))
    h = h.ljust(252, b"\0")
    return h + struct.pack("<I", crc32c(h))


def unpack_slot_header(h: bytes) -> dict:
    n = struct.calcsize(SLOT_HDR_FMT)
    (magic, layout, slot, kind, ln, c, sha, bid, tx, rx, design, stamp,
     le, ebr, pll, timing, _, setup, hold) = struct.unpack(SLOT_HDR_FMT, h[:n])
    return {"valid": magic == SLOT_MAGIC and struct.unpack("<I", h[252:256])[0] == crc32c(h[:252]),
            "slot": slot, "kind": KIND_NAMES.get(kind, kind), "test_image": kind == KIND_TEST,
            "bit_length": ln, "bit_crc32c": f"0x{c:08X}", "bit_sha256": sha.hex(),
            "build_id": f"0x{bid:08X}", "phy_tx_delay": f"0x{tx:04X}", "phy_rx_delay": f"0x{rx:04X}",
            "design": design.rstrip(b"\0").decode("ascii", "replace"), "stamp_utc": stamp.rstrip(b"\0").decode("ascii", "replace"),
            "le": le or None, "ebr": ebr or None, "pll": pll or None,
            "timing": {"accepted": bool(timing & T_ACCEPTED), "internal_met": bool(timing & T_INTERNAL),
                       "rgmii_io_constrained": bool(timing & T_RGMII_IO), "waived": bool(timing & T_WAIVED),
                       "worst_setup_ps": setup, "worst_hold_ps": hold}}


def record_resources(rec: dict, waived: bool = False) -> dict:
    """LE/EBR/PLL and the timing verdict of build_record.json (build/run_build.ps1) for the header."""
    t = rec.get("timing") or {}
    doms = t.get("domains") or []
    flags = (T_ACCEPTED if rec.get("timing_accepted") or waived else 0) | (T_INTERNAL if t.get("internal_met") else 0) \
        | (T_RGMII_IO if rec.get("rgmii_io_constrained") else 0) | (T_WAIVED if waived else 0)
    return {"le": rec.get("le"), "ebr": rec.get("ebr"), "pll": rec.get("pll"), "timing": flags,
            "setup_wns_ps": min((d["setup_wns_ps"] for d in doms), default=0),
            "hold_wns_ps": min((d["hold_wns_ps"] for d in doms), default=0)}


def phy_timing_gate(rec: dict, tx: int, rx: int):
    """Keep the manifest PHY mode consistent with the SDC used for this build."""
    contract = rec.get('phy_timing')
    if contract is None:   # old build records have no PHY-mode contract
        return
    if not isinstance(contract, dict):
        raise SystemExit('invalid phy_timing contract in build record')
    for port, value in (('tx', tx), ('rx', rx)):
        mask, wanted = contract.get(port + '_mask'), contract.get(port + '_value')
        if (type(mask) is not int or type(wanted) is not int or not 0 < mask <= 0xFFFF
                or wanted < 0 or wanted & ~mask):
            raise SystemExit('invalid phy_timing {} mask/value'.format(port))
        if value & mask != wanted:
            raise SystemExit('PHY {}=0x{:04X} conflicts with build timing: mask 0x{:04X} must be 0x{:04X}'.format(
                port.upper(), value, mask, wanted))


def timing_gate(rec: dict, diagnostic: bool, waiver_checked=()) -> tuple:
    """2026-12-05 audit 07 finding 3: "completed" is not timing closure. A release slot needs
    timing_accepted (routed, every domain's setup and hold >= 0, no FAILED message, no
    unconstrained clock, RGMII TX output delays constrained). --diagnostic installs anything
    else, marked as such in the header (/api/id fpga.img = "diag")."""
    if rec.get("timing_accepted") is True:
        return KIND_RELEASE, False
    if rec.get("timing_accepted_with_waivers") is True:
        waivers = rec.get("timing_waivers_applied") or []
        # Older PowerShell build scripts unwrap a one-element array to an object.
        if isinstance(waivers, dict):
            waivers = [waivers]
        if not isinstance(waivers, list) or not all(
                isinstance(w, dict) and isinstance(w.get("id"), str) and w["id"].strip()
                for w in waivers):
            raise SystemExit("invalid timing_waivers_applied: expected waiver objects with nonempty string ids")
        ids = [w["id"] for w in waivers]
        missing = [i for i in ids if i not in set(waiver_checked)]
        if ids and not missing:
            print("release slot with waived timing: " + ", ".join(ids) + " (board check confirmed by --waiver-checked)")
            return KIND_RELEASE, True
        if not diagnostic:
            raise SystemExit("timing met only with waivers " + ", ".join(ids) + "; their board checks have not been confirmed.\n  "
                             + "\n  ".join(f"{w.get('id')}: {w.get('board_check')}" for w in waivers)
                             + "\n  after the check passed on this build: --waiver-checked " + " --waiver-checked ".join(missing)
                             + "; for the board test itself use a volatile load, or --diagnostic")
    t = rec.get("timing")
    why = ("the record has no timing verdict (run_build.ps1 before 2026-12-05)" if t is None else
           f"routed={rec.get('routed')}, internal_met={t.get('internal_met')}, "
           f"rgmii_io_constrained={rec.get('rgmii_io_constrained')}, unconstrained_clock={t.get('unconstrained_clock')}, "
           "domains " + ", ".join(f"{d['clock']} setup {d['setup_wns_ps']} hold {d['hold_wns_ps']} ps" for d in t.get("domains") or []))
    if not diagnostic:
        raise SystemExit("timing not accepted: " + why + "\n  a release slot needs build_record.json timing_accepted = true; "
                         "use --diagnostic to install it as a marked diagnostic image")
    print("DIAGNOSTIC image (timing not accepted): " + why)
    return KIND_DIAG, False


# ------------------------------------------------------------------ main
def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bit")
    ap.add_argument("--record", help="build_record.json from build/run_build.ps1 (build ID, .bit SHA-256)")
    ap.add_argument("--build-id", type=lambda s: int(s, 0), help="only with --test-image, or to cross-check the record")
    ap.add_argument("--phy-tx", type=lambda s: int(s, 0))
    ap.add_argument("--phy-rx", type=lambda s: int(s, 0))
    ap.add_argument("--current", help="read-back of 0x300000..0x301FFF (8 KiB) for an update")
    ap.add_argument("--outdir")
    ap.add_argument("--test-image", action="store_true", help="R-4: deliberately non-booting image (no record needed)")
    ap.add_argument("--diagnostic", action="store_true",
                    help="accept a build whose record is not timing_accepted; the slot header marks it diagnostic")
    ap.add_argument("--waiver-checked", action="append", default=[], metavar="ID",
                    help="the board check of this timing waiver passed on this build (repeat per waiver)")
    ap.add_argument("--inspect", help="decode a manifest read-back (8 KiB from 0x300000, or one 256-byte page)")
    ap.add_argument("--inspect-slot", help="decode a slot image or a read-back of a slot")
    a = ap.parse_args()

    if crc32c(b"123456789") != 0xE3069283:
        raise SystemExit("CRC-32C self-test failed")

    if a.inspect:
        raw = pathlib.Path(a.inspect).read_bytes()
        pages = [raw[0:256], raw[0x1000:0x1100]] if len(raw) >= 0x1100 else [raw[:256]]
        for i, p in enumerate(pages):
            print(f"copy {'AB'[i]} @0x{MAN_ADDR[i]:06X}:\n{describe(unpack_manifest(p))}")
        if len(pages) == 2:
            i, m = pick(unpack_manifest(pages[0]), unpack_manifest(pages[1]))
            print("firmware uses:", "none (no valid copy)" if m is None else f"copy {'AB'[i]}, sequence {m['sequence']}")
            if m is not None:
                b = boot_choice(m)
                print("boot loads:", "no bootable slot" if b is None else f"slot {b}")
        return 0
    if a.inspect_slot:
        raw = pathlib.Path(a.inspect_slot).read_bytes()
        h = unpack_slot_header(raw[:SLOT_HDR])
        print(json.dumps(h, indent=1))
        if h["valid"]:
            bit = raw[SLOT_HDR:SLOT_HDR + h["bit_length"]]
            ok = len(bit) == h["bit_length"] and f"0x{crc32c(bit):08X}" == h["bit_crc32c"]
            print("bitstream CRC-32C matches the header:", ok)
            return 0 if ok else 1
        return 1

    if not (a.bit and a.outdir and a.phy_tx is not None and a.phy_rx is not None):
        ap.error("--bit, --phy-tx, --phy-rx and --outdir are required (or use --inspect / --inspect-slot)")
    bit = pathlib.Path(a.bit).read_bytes()
    fields = parse_bit(bit)
    if not fields.get("Architecture", "").upper().startswith("SEALION") or "sl2-12" not in fields.get("Device", "").lower():
        raise SystemExit(f"bitstream is not for a SEALION SL2-12 device: {fields}")
    if len(bit) > BIT_MAX:
        raise SystemExit(f".bit is {len(bit)} B, a slot holds {BIT_MAX} B")
    if not (0 <= a.phy_tx <= 0xFFFF and 0 <= a.phy_rx <= 0xFFFF):
        raise SystemExit("PHY delay values are 16-bit register values")

    if a.test_image:
        if a.build_id is None:
            raise SystemExit("--test-image needs --build-id (any value the FPGA will not report)")
        build_id, stamp = a.build_id, "R-4 test image"
        kind, res = KIND_TEST, {}
    else:
        if not a.record:
            raise SystemExit("--record is required for a real install (it ties the .bit to its BUILD_ID)")
        rec = json.loads(pathlib.Path(a.record).read_text(encoding="utf-8-sig"))
        if not rec.get("completed"):
            raise SystemExit("build_record.json says the build did not complete")
        if rec.get("bit_sha256") and rec["bit_sha256"].lower() != hashlib.sha256(bit).hexdigest():
            raise SystemExit("the .bit does not match the SHA-256 in build_record.json")
        if not rec.get("bit_sha256"):
            print("warning: build_record.json has no bit_sha256 (older run_build.ps1); BUILD_ID taken on trust")
        build_id, stamp = int(rec["build_id"], 16), rec.get("stamp_utc", "")
        if a.build_id is not None and a.build_id != build_id:
            raise SystemExit(f"--build-id 0x{a.build_id:08X} differs from the record's {rec['build_id']}")
        phy_timing_gate(rec, a.phy_tx, a.phy_rx)
        kind, waived = timing_gate(rec, a.diagnostic, a.waiver_checked)
        res = record_resources(rec, waived)

    # ---- manifest: first install or update
    plan_manifest = []
    if a.current:
        cur = pathlib.Path(a.current).read_bytes()
        if len(cur) < 0x1100:
            raise SystemExit("--current must be a read of 0x300000..0x301FFF (both copies)")
        ma, mb = unpack_manifest(cur[0:256]), unpack_manifest(cur[0x1000:0x1100])
        idx, m = pick(ma, mb)
        if m is None:
            raise SystemExit("no valid manifest copy in --current: use a first install instead")
        print(f"current manifest (copy {'AB'[idx]}):\n{describe(m)}")
        running = boot_choice(m)
        if running is None:
            raise SystemExit("the current manifest has no bootable slot: repair it with a first install instead")
        slot = 1 - running                                # never write the slot the board boots from
        if m["slot"][slot]["state"] == SLOT_CONFIRMED and m["slot"][running]["state"] != SLOT_CONFIRMED:
            raise SystemExit(f"slot {slot} holds the only CONFIRMED image while slot {running} is still on trial: "
                             "wait until the trial is confirmed (10 min after a good boot) or it fails")
        if m["slot"][running]["state"] != SLOT_CONFIRMED:
            print(f"warning: the running slot {running} is not CONFIRMED; if the new trial fails there is no fallback")
        print(f"board boots slot {running}; the new image goes to slot {slot}")
        new = json.loads(json.dumps(m))
        new["sequence"] = (m["sequence"] + 1) & 0xFFFFFFFF
        target = 1 - idx                                  # fw/store.c write_rec: overwrite the other copy
        copies = [target]
    else:
        slot = 0
        new = {"sequence": 1, "active": 0, "slot": [None, None]}
        new["slot"][1] = {"offset": 0, "length": 0, "crc32c": 0, "sha256": "00" * 32, "build_id": 0,
                          "phy_tx_delay": 0, "phy_rx_delay": 0, "state": SLOT_EMPTY, "boot_attempts": 0}
        copies = [0, 1]
    new["slot"][slot] = {"offset": SLOT_BASE[slot] + SLOT_HDR, "length": len(bit), "crc32c": crc32c(bit),
                         "sha256": hashlib.sha256(bit).hexdigest(), "build_id": build_id,
                         "phy_tx_delay": a.phy_tx, "phy_rx_delay": a.phy_rx, "state": SLOT_TRIAL, "boot_attempts": 0}
    new["active"] = slot
    page = pack_manifest(new)

    out = pathlib.Path(a.outdir)
    out.mkdir(parents=True, exist_ok=True)
    slot_img = pack_slot_header(slot, bit, build_id, a.phy_tx, a.phy_rx, fields.get("Design name", ""), stamp, kind, res) + bit
    (out / f"fpga_slot{slot}.bin").write_bytes(slot_img)
    for c in copies:
        name = f"manifest_{'ab'[c]}.bin"
        (out / name).write_bytes(page)
        plan_manifest.append((name, MAN_ADDR[c]))

    # ---- the flash_writer plan, in the order that keeps the board bootable at every step:
    # the slot first (not referenced yet), then the manifest that points at it
    steps = [{"file": f"fpga_slot{slot}.bin", "addr": SLOT_BASE[slot], "bytes": len(slot_img),
              "sha256": hashlib.sha256(slot_img).hexdigest()}]
    steps += [{"file": n, "addr": ad, "bytes": 256, "sha256": hashlib.sha256(page).hexdigest()} for n, ad in plan_manifest]
    plan = {"made_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(), "mode": "update" if a.current else "first install",
            "test_image": a.test_image, "kind": KIND_NAMES[kind], "resources_timing": res, "bit": str(a.bit), "bit_fields": fields, "build_id": f"0x{build_id:08X}",
            "slot": slot, "manifest": unpack_manifest(page), "steps": steps,
            "commands": [f"python flash_writer.py write-ext --image {out / s['file']} --addr 0x{s['addr']:06X}" for s in steps],
            "note": "each command prints its own plan and approval token; write the slot before the manifest"}
    (out / "install_plan.json").write_text(json.dumps(plan, indent=1), encoding="utf-8")
    print(f"\nnew manifest (sequence {new['sequence']}):\n{describe(unpack_manifest(page))}")
    print("\nflash_writer steps, in this order:")
    for c in plan["commands"]:
        print("  " + c)
    print(f"\nplan: {out / 'install_plan.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
