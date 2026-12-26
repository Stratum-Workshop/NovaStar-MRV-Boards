import serial,json
from serial.tools.list_ports import comports
from pathlib import Path
b=Path(__file__).parent
p=[p.device for p in comports() if p.serial_number=='EEEEEEEEEEEEEEEE'][0]
with serial.Serial(p,115200,timeout=15) as s,(b/'mdio_after_mcu_reset.jsonl').open('w') as f:
 def q(c,n=1):
  s.write((c+'\n').encode())
  for _ in range(n):print(s.readline().decode().strip(),flush=True)
 q('p 10 11 1000 1 0 1 0 1');q('i',2);s.write(b'n\n')
 while True:
  line=s.readline().decode();assert line
  f.write(line);f.flush();r=json.loads(line)
  if r.get('present') or r['kind'] not in ['phy_id']:print(line.strip(),flush=True)
  if r['kind']=='mdio_finished' or 'error' in r:break
