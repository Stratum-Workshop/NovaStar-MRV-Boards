"""Read the RAM GPIO observer; never configure connector pins as outputs."""
import argparse
import json
import time
from pathlib import Path
import serial
import serial.tools.list_ports

parser = argparse.ArgumentParser()
parser.add_argument("--port")
parser.add_argument("--seconds", type=float, default=5)
parser.add_argument("--output", default="pico_capture.jsonl")
args = parser.parse_args()
port = args.port
if not port:
    found = [p for p in serial.tools.list_ports.comports()
             if p.vid == 0x2e8a and p.serial_number == "EEEEEEEEEEEEEEEE"]
    if len(found) != 1:
        raise SystemExit("Select the observer's COM port explicitly using --port.")
    port = found[0].device
print("Observer port:", port)
with serial.Serial(port, 115200, timeout=0.2) as device, \
        Path(args.output).open("w", encoding="utf-8") as out:
    device.write(b"zs")
    end = time.monotonic() + args.seconds
    while time.monotonic() < end:
        line = device.readline().decode(errors="replace").strip()
        if not line:
            continue
        print(line, flush=True)
        if line.startswith("{"):
            json.loads(line)
            out.write(line + "\n")

