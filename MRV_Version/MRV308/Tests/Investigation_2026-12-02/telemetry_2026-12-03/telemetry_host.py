import json,time,datetime,argparse
from pathlib import Path
import serial
from serial.tools.list_ports import comports
b=Path(__file__).parent
p=argparse.ArgumentParser();p.add_argument('action',choices=['regs','mcu','pico']);p.add_argument('--repeat',type=int,default=3);a=p.parse_args()
commands={'regs':('tr','telemetry_regs_finished'),'mcu':('tm','mcu_adc_finished'),'pico':('tp','pico_adc_finished')}
port=[p.device for p in comports() if p.serial_number=='EEEEEEEEEEEEEEEE'][0]
with serial.Serial(port,115200,timeout=15) as s,(b/'telemetry_raw.jsonl').open('a',encoding='utf-8') as log:
 s.reset_input_buffer();s.write(b'?\n');info=json.loads(s.readline());print(info,flush=True);assert info['version']=='bridge-5.0'
 for k in range(a.repeat):
  cmd,end=commands[a.action];s.write((cmd+'\n').encode())
  while True:
   line=s.readline();assert line,'Pico timeout'
   r=json.loads(line);out={'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'run':k,'action':a.action,'response':r};log.write(json.dumps(out)+'\n');log.flush()
   print(json.dumps(r),flush=True)
   if 'error' in r:raise RuntimeError(r)
   if r.get('kind')==end:
    if a.action!='pico':assert r['success'],r
    if a.action=='mcu':assert r['configuration_restored'] and r['mcu_still_halted'],r
    break
  if k+1<a.repeat:time.sleep(1)
