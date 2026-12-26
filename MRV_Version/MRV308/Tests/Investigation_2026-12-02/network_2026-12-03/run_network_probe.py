from pathlib import Path
import json,time,sys
import serial
from serial.tools.list_ports import comports

base=Path(__file__).resolve().parent
base.mkdir(exist_ok=True)
dest=base/(sys.argv[1] if len(sys.argv)>1 else 'mdio_scan_01.jsonl')
ports=[p.device for p in comports() if p.vid==0x2e8a and p.serial_number=='EEEEEEEEEEEEEEEE']
assert len(ports)==1,ports
with dest.open('x',encoding='utf-8') as log,serial.Serial(ports[0],115200,timeout=30) as s:
    def get():
        while True:
            raw=s.readline()
            if not raw:raise TimeoutError('Pico timeout; MDIO firmware has autonomous cleanup')
            if raw.strip():
                r=json.loads(raw);log.write(json.dumps(r)+'\n');log.flush()
                if r.get('kind')!='phy_id' or r.get('present'):print(r,flush=True)
                return r
    def cmd(c):s.write((c+'\n').encode());return get()
    try:
        s.reset_input_buffer();r=cmd('?');assert r['version'].startswith('network')
        assert cmd('p 10 11 1000 1 0 1 0 1')['stable_arm_dpidr']
        s.write(b'i\n');get();get()
        s.write(b'n\n')
        while True:
            r=get()
            if r.get('kind')=='mdio_finished' or 'error' in r:break
        assert cmd('p 10 11 1000 1 0 1 0 1')['stable_arm_dpidr']
        s.write(b'i\n');get();get()
        for addr in [0xe000ed08,0xe000edf0,0x48000400,0x48000404,0x4800040c,0x48000414,0xe0042004]:cmd('m %08x 1'%addr)
    finally:cmd('x')
print('SAVED',dest,flush=True)
