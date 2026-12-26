"""MRV308_Rebuild - guided analog calibration over the USART0 service console (test M-3,
MON-06/07/09). STATUS: written offline 2026-12-03, not run. Needs pyserial.

Connect a 3.3 V USB-UART adapter to J6: adapter RX <- J6(6) (PA9 TX), adapter TX ->
J6(8) (PA10 RX), GND. 115200 8N1. The board must run the Rebuild GD32 firmware.

The operator reads a meter; the script sends the fw/calib.c commands and records every
"cal:" answer line:
  1. cal note <meter>                    meter model / serial, stored with the record
  2. cal vdda <mV>                       optional: meter on VDDA (U5 VDDA pin, or the 3.3 V
                                         rail if VDDA is tied to it - VERIFY on the board)
  3. cal pa2 <mV>  x N (2..4)            bench supply set to each level, meter at the board
                                         input J6(10); default levels 4.5 V and 5.2 V (M-3)
  4. cal pa2 fit                         least squares; residual per point
  5. cal check <mV>                      a further level, not used in the fit: the error
                                         there is the honest accuracy statement
  6. cal tmcu <cdeg>                     optional: reference thermometer at the GD32, after the
                                         board has been powered long enough to settle
  7. cal save                            only after an explicit "yes"
  8. with --board: /api/s vin and /api/id cal version must agree with the console
Evidence: evidence/cal_pa2.json (inputs, every answer line, fit, check, pass/fail).

  python cal_session.py --port COM7 --meter "UT61E SN1234" --board 192.168.1.57
"""
import argparse
import json
import time

from boardlib import evidence, get_json, utc_iso, write_json


class Console:
    def __init__(self, port):
        import serial
        self.s = serial.Serial(port, 115200, timeout=0.2)
        self.log = []

    def cmd(self, text, quiet_s=1.0, max_s=10.0):
        """Send a line; collect answer lines until none arrive for quiet_s."""
        self.s.reset_input_buffer()
        self.s.write((text + "\r\n").encode())
        out, last, t0 = [], time.monotonic(), time.monotonic()
        while time.monotonic() - last < quiet_s and time.monotonic() - t0 < max_s:
            raw = self.s.readline()
            if raw.strip():
                last = time.monotonic()
                line = raw.decode("ascii", "replace").strip()
                out.append(line)
                print("   ", line)
        rec = {"utc": utc_iso(), "sent": text, "lines": out, "parsed": [parse(l) for l in out if l.startswith("cal:")]}
        self.log.append(rec)
        return rec["parsed"]


def parse(line):
    """'cal: what k=v k=v' -> {'what': ..., k: v}"""
    parts = line[4:].strip().split(" ")
    d = {"what": parts[0]}
    for p in parts[1:]:
        if "=" in p:
            k, v = p.split("=", 1)
            try:
                d[k] = float(v) if "." in v else int(v)
            except ValueError:
                d[k] = v
    return d


def first(parsed, what):
    return next((p for p in parsed if p["what"] == what), None)


def ask_mv(prompt, allow_blank=False):
    while True:
        s = input(prompt + (" [blank = skip]" if allow_blank else "") + ": ").strip().replace(",", ".")
        if not s and allow_blank:
            return None
        try:
            v = float(s)
            return int(round(v * 1000)) if v < 100 else int(round(v))      # volts or millivolts
        except ValueError:
            print("  enter a number in V (e.g. 4.512) or mV (e.g. 4512)")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", required=True)
    ap.add_argument("--meter", required=True, help="meter model and serial, stored as the record's note")
    ap.add_argument("--levels", default="4.5,5.2", help="supply levels in V for the fit points (2..4)")
    ap.add_argument("--check-level", default="4.9")
    ap.add_argument("--tolerance-mv", type=int, default=50, help="pass limit for the check point")
    ap.add_argument("--board", help="board IP, to cross-check /api/s and /api/id after saving")
    a = ap.parse_args()
    levels = [float(x) for x in a.levels.split(",")]
    if not 2 <= len(levels) <= 4:
        raise SystemExit("2..4 levels")

    c = Console(a.port)
    result = {"utc_start": utc_iso(), "meter": a.meter, "levels_v": levels, "check_level_v": float(a.check_level)}
    print("current state:")
    rec = c.cmd("cal show")
    if not first(rec, "record"):
        raise SystemExit("no 'cal: record' answer: is the Rebuild firmware running and the UART wired?")
    c.cmd("cal pa2 reset")
    c.cmd("cal note " + a.meter[:23])

    v = ask_mv("1) Meter on VDDA (3.3 V rail at the GD32), reading")
    if v is not None:
        r = first(c.cmd(f"cal vdda {v}"), "vdda")
        result["vdda"] = {"meter_mv": v, "answer": r}

    points = []
    for i, lv in enumerate(levels):
        input(f"2.{i + 1}) Set the bench supply to about {lv:.2f} V, wait 10 s, press Enter")
        mv = ask_mv(f"    meter reading at the board input J6(10)")
        r = first(c.cmd(f"cal pa2 {mv}", quiet_s=1.5), "pa2_point")
        if not r:
            raise SystemExit("point rejected - see the answer above")
        points.append({"level_v": lv, "meter_mv": mv, "answer": r})
    result["points"] = points

    fit = c.cmd("cal pa2 fit")
    result["fit"] = first(fit, "pa2_fit")
    result["fit_points"] = [p for p in fit if p["what"] == "fit_point"]
    if not result["fit"]:
        raise SystemExit("fit rejected - see the answer above")

    input(f"3) Set the supply to about {a.check_level} V (not one of the fit levels), wait 10 s, press Enter")
    mv = ask_mv("    meter reading at the board input")
    chk = first(c.cmd(f"cal check {mv}", quiet_s=1.5), "check")
    result["check"] = chk

    t = input("4) Reference temperature at the GD32 in degC [blank = skip]: ").strip().replace(",", ".")
    if t:
        result["tmcu"] = first(c.cmd(f"cal tmcu {int(round(float(t) * 100))}"), "tmcu")

    ok_check = bool(chk) and abs(chk.get("error_mv", 1e9)) <= a.tolerance_mv
    result["check_pass"] = ok_check
    print(f"\ncheck point error: {chk.get('error_mv') if chk else '?'} mV (limit {a.tolerance_mv} mV)")
    if input("5) Save this calibration to the board's Flash? Type yes to save: ").strip().lower() == "yes":
        result["saved"] = first(c.cmd("cal save", quiet_s=2.0), "saved")
    else:
        result["saved"] = None
        print("not saved: the board keeps using it until reboot only")

    if a.board:
        time.sleep(2)
        s, i = get_json(a.board, "/api/s"), get_json(a.board, "/api/id")
        vin = s["sens"]["vin"]
        result["api"] = {"vin": vin, "cal": i.get("cal")}
        live = first(c.cmd("cal show"), "live")
        if live and vin[0] is not None and "vin_mv" in live:
            result["api"]["vin_api_minus_console_mv"] = round(vin[0] * 1000 - live["vin_mv"])
        if result["saved"]:
            result["api"]["version_matches"] = i.get("cal", {}).get("version") == result["saved"].get("version")

    result["console"] = c.log
    result["utc_end"] = utc_iso()
    result["pass"] = ok_check and bool(result["saved"])
    write_json(evidence("cal_pa2.json"), result)
    print("PASS" if result["pass"] else "NOT PASSED (check error or not saved)")
    return 0 if result["pass"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
