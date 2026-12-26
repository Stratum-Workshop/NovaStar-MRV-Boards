from pathlib import Path
import json
import serial
from serial.tools.list_ports import comports
base=Path(__file__).resolve().parent
ports=[p.device for p in comports() if p.vid==0x2e8a and p.serial_number=='EEEEEEEEEEEEEEEE'];assert len(ports)==1
rows=[]
with serial.Serial(ports[0],115200,timeout=5) as s:
    def get():
        while True:
            raw=s.readline()
            if not raw:raise TimeoutError()
            if raw.strip():
                r=json.loads(raw);rows.append(r);return r
    def cmd(c):s.write((c+'\n').encode());return get()
    try:
        s.reset_input_buffer();assert cmd('?')['version']=='1.0'
        assert cmd('p 10 11 1000 1 0 1 0 1')['stable_arm_dpidr']
        s.write(b'i\n');get();get()
        for addr in [0xe000ed08,0xe000edf0,0x48000400,0x48000404,0x4800040c,0x48000414,0xe0042004,0x40021024]:cmd('m %08x 1'%addr)
    finally:cmd('x')
mem={r['address']:r['words'][0] for r in rows if r.get('kind')=='memory'}
assert mem['e000ed08']=='08000d00'
assert not (int(mem['e000edf0'],16)&0x20003)
assert mem['48000400']=='0000014c' and mem['48000404']=='00000000' and mem['4800040c']=='00000940'
assert mem['e0042004']=='00000000'
(base/'final_readonly_state.json').write_text(json.dumps(rows,indent=2),encoding='utf-8')
print('RESTORED_READONLY_PICO_AND_RUNNING_MCU',mem)
