import serial,json,time,struct,datetime,zlib,ipaddress
from pathlib import Path
from serial.tools.list_ports import comports
b=Path(__file__).parent
p=[p.device for p in comports() if p.serial_number=='EEEEEEEEEEEEEEEE'][0]
with serial.Serial(p,115200,timeout=10) as s:
 def q(c):
  s.write((c+'\n').encode());return json.loads(s.readline())
 previous=None;end=time.monotonic()+44
 while time.monotonic()<end:
  r=q('r');raw=bytes.fromhex(r['hex']);assert raw[:4]==b'MRV3'
  vals=struct.unpack('!17I',raw[16:84]);offers=vals[6]
  if previous is not None and offers!=previous:
   cap=q('cr');d=bytes.fromhex(cap['hex']);n=int.from_bytes(d[4:6],'big');d=d[16:16+n]
   name='offer_trigger_'+datetime.datetime.now().strftime('%Y%m%d_%H%M%S')
   (b/(name+'.bin')).write_bytes(d);(b/(name+'.json')).write_text(json.dumps(cap))
   print('CAPTURE',name,n,d.hex(),flush=True)
   break
  if previous!=offers:print('STATUS',offers,'state',raw[6],'discovers',vals[5],flush=True)
  previous=offers;time.sleep(.02)
