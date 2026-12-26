import serial,json,time,struct,datetime
from pathlib import Path
from serial.tools.list_ports import comports
b=Path(__file__).parent
p=[p.device for p in comports() if p.serial_number=='EEEEEEEEEEEEEEEE'][0]
with serial.Serial(p,115200,timeout=12) as s,(b/'request_loopback.jsonl').open('w') as log:
 def q(c,kind=None):
  s.write((c+'\n').encode())
  while True:
   line=s.readline();assert line
   r=json.loads(line);log.write(json.dumps(r)+'\n');log.flush()
   if 'error' in r:raise RuntimeError(r)
   if kind is None or r.get('kind')==kind:return r
 def bmcr(v):
  r=q('j 2 0 0 '+v,'phy_access');assert r['success'];print('BMCR',r,flush=True)
 try:
  bmcr('1040');previous=None;end=time.monotonic()+44
  while time.monotonic()<end:
   r=q('r');raw=bytes.fromhex(r['hex']);vals=struct.unpack('!17I',raw[16:84]);offers=vals[6]
   if previous is not None and offers!=previous:
    print('OFFER_TRIGGER',offers,'state',raw[6],flush=True);bmcr('4140');time.sleep(6)
    cap=q('cr');d=bytes.fromhex(cap['hex']);n=int.from_bytes(d[4:6],'big');d=d[16:16+n]
    (b/'hardware_request_loopback.bin').write_bytes(d);print('LOOPBACK_PACKET',len(d),d.hex(),flush=True)
    break
   previous=offers;time.sleep(.02)
 finally:bmcr('1040')
