from pathlib import Path
import json,time,struct
import serial
from serial.tools.list_ports import comports
base=Path(__file__).resolve().parents[3]/'Tests/Investigation_2026-12-02'
backups = base.parents[1]/'Programming/Backups/original'
out=base/'analysis/swd_pico_steady_state';out.mkdir(parents=True,exist_ok=True)
ports=[p.device for p in comports() if p.vid==0x2e8a and p.serial_number=='EEEEEEEEEEEEEEEE'];assert len(ports)==1
records=[]
def get(s):
    while True:
        raw=s.readline()
        if not raw:raise TimeoutError()
        if raw.strip():return json.loads(raw)
def cmd(s,text):s.write((text+'\n').encode());r=get(s);records.append(r);return r
with serial.Serial(ports[0],115200,timeout=5) as s:
    try:
        s.reset_input_buffer();print(cmd(s,'?'),flush=True)
        r=cmd(s,'p 10 11 1000 1 0 1 0 1');assert r['stable_arm_dpidr'];print(r,flush=True)
        s.write(b'i\n');records.extend([get(s),get(s)])
        for name,address,count in [('CPUID',0xe000ed00,1),('VTOR',0xe000ed08,1),('DHCSR',0xe000edf0,1),
            ('DBG_ID_E0042000',0xe0042000,3),('GPIOA',0x48000000,10),('GPIOB',0x48000400,10),
            ('GPIOF',0x48001400,10),('RCU',0x40021000,14),('SPI0_CFG',0x40013000,3),('USART0_CFG',0x40013800,8),
            ('FMC_OBSTAT',0x4002201c,1),('ADC_CFG_00_20',0x40012400,9),('ADC_CFG_2C_38',0x4001242c,4)]:
            r=cmd(s,'m %08x %d'%(address,count));r['name']=name;print(name,r,flush=True)
        (out/'registers.json').write_text(json.dumps(records,indent=2),encoding='utf-8')
        data={r['name']:r for r in records if 'name' in r}
        decoded=[]
        mode_names=['input','output','alternate','analog'];pull_names=['none','pullup','pulldown','reserved']
        for port in ['GPIOA','GPIOB','GPIOF']:
            row=data[port]
            if row['completed']!=10:continue
            w=[int(x,16) for x in row['words']]
            for pin in range(16):
                if port=='GPIOF' and pin not in [0,1]:continue
                decoded.append({'port':port,'pin':pin,'mode':mode_names[(w[0]>>(2*pin))&3],
                    'open_drain':bool(w[1]&(1<<pin)),'speed_code':(w[2]>>(2*pin))&3,'pull':pull_names[(w[3]>>(2*pin))&3],
                    'input_level':(w[4]>>pin)&1,'output_latch':(w[5]>>pin)&1,'alternate_function':(w[8+pin//8]>>(4*(pin%8)))&15})
        (out/'gpio_decoded.json').write_text(json.dumps(decoded,indent=2),encoding='utf-8')
        for r in decoded:print('PIN',r,flush=True)
    finally:print(cmd(s,'x'),flush=True)
