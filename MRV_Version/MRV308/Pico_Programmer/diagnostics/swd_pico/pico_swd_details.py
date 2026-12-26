"""Read identifiers, option bytes, ROM, live SRAM and GPIO configuration; no memory writes."""
import json,time,struct,hashlib
from pathlib import Path
import serial
from serial.tools.list_ports import comports
base=Path(__file__).resolve().parents[3]/'Tests/Investigation_2026-12-02'
backups = base.parents[1]/'Programming/Backups/original'
out=backups/'mcu_pico_swd';out.mkdir(parents=True,exist_ok=True)
ports=[p.device for p in comports() if p.vid==0x2e8a and p.serial_number=='EEEEEEEEEEEEEEEE'];assert len(ports)==1
records=[]
def receive(s):
    while True:
        raw=s.readline()
        if not raw:raise TimeoutError('No response')
        if raw.strip():return json.loads(raw)
def cmd(s,text):s.write((text+'\n').encode());r=receive(s);records.append(r);return r
def attach(s,speed=1000):
    r=cmd(s,'p 10 11 %d 1 0 1 0 1'%speed);assert r['stable_arm_dpidr'],r
    s.write(b'i\n');a=receive(s);b=receive(s);records.extend([a,b]);assert a['setup_writes_ok'] and b['ack']==1 and b['parity_ok'],[a,b]
def read(s,name,address,words):
    r=cmd(s,'m %08x %d'%(address,words));r['name']=name
    print(name,r,flush=True);return r
def dump(s,name,address,size):
    data=bytearray()
    for offset in range(0,size,1024):
        count=min(1024,size-offset)//4;r=cmd(s,'m %08x %d'%(address+offset,count));assert r['completed']==count,(name,offset,r)
        data.extend(b''.join(struct.pack('<I',int(x,16)) for x in r['words']))
    p=out/(name+'.bin');p.write_bytes(data);print('DUMP',name,len(data),hashlib.sha256(data).hexdigest(),flush=True)
    return bytes(data)
with serial.Serial(ports[0],115200,timeout=10) as s:
    try:
        s.reset_input_buffer();print(cmd(s,'?'),flush=True)
        # Explicitly test the inverse assignment requested by the user.
        for dio,clk,speed,method,reset in [(11,10,100,1,0),(11,10,10,1,0),(11,10,100,0,1),
                (10,11,1,1,0),(10,11,10,1,0),(10,11,100,1,0),(10,11,500,1,0),
                (10,11,1000,1,0),(10,11,100,0,0),(10,11,100,1,1),(10,11,100,1,3)]:
            r=cmd(s,'p %d %d %d %d %d 1 0 1'%(dio,clk,speed,method,reset))
            print('PIN_TEST',r,flush=True)
        attach(s)
        for name,address,count in [('CPUID',0xe000ed00,1),('VTOR',0xe000ed08,1),('DHCSR',0xe000edf0,1),
            ('FPU_MVFR',0xe000ef40,3),('FMC',0x40022000,9),('FMC_PID',0x40022100,1),
            ('DBG_ID',0x40015800,3),('UID96',0x1ffff7ac,3),('DENSITY_F7CC',0x1ffff7cc,1),
            ('DENSITY_F7E0',0x1ffff7e0,1),('GPIOA',0x48000000,10),('GPIOB',0x48000400,10),
            ('GPIOF',0x48001400,10),('RCU',0x40021000,14),('SPI0_CFG',0x40013000,3),
            ('USART0_CFG',0x40013800,8),('OPTION_BYTES',0x1ffff800,4)]:
            r=read(s,name,address,count)
            if r['completed']!=count:attach(s) # Clear sticky fault without changing target memory.
        for name,address,size in [('system_rom_1FFFEC00_read1',0x1fffec00,3072),('system_rom_1FFFEC00_read2',0x1fffec00,3072),
                ('live_sram_20000000',0x20000000,8192),('option_bytes_1FFFF800',0x1ffff800,16)]:
            try:dump(s,name,address,size)
            except Exception as e:print('REGION_READ_FAILED',name,repr(e),flush=True);attach(s)
    finally:
        try:print(cmd(s,'x'),flush=True)
        finally:(out/'pin_tests_and_registers.json').write_text(json.dumps(records,indent=2),encoding='utf-8')
