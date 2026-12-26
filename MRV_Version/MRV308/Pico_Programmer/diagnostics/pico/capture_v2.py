"""Passive MRV308 RAM observer client; never sends output-enable commands."""
import argparse,json,time,struct,hashlib
from pathlib import Path
import serial
from serial.tools.list_ports import comports

p=argparse.ArgumentParser();p.add_argument('--port');p.add_argument('--out',required=True)
p.add_argument('--seconds',type=float,default=10);p.add_argument('--capture',type=int,nargs='*',default=[])
p.add_argument('--analog',action='store_true');p.add_argument('--packed',action='store_true');p.add_argument('--uart-trigger',action='store_true');a=p.parse_args()
out=Path(a.out);out.mkdir(parents=True,exist_ok=True)
ports=[x for x in comports() if x.vid==0x2e8a and x.serial_number=='EEEEEEEEEEEEEEEE']
port=a.port or (ports[0].device if len(ports)==1 else None)
if not port: raise SystemExit('Observer COM port ambiguous: '+repr([(x.device,x.serial_number) for x in comports()]))
pins=[0,1,2,3,4,5,6,7,8,9,28]
def get_json(s,timeout=10):
    t=time.monotonic()+timeout
    while time.monotonic()<t:
        raw=s.readline()
        if not raw.strip():continue
        try:return json.loads(raw)
        except Exception:print('NONJSON',repr(raw[:160]))
    raise TimeoutError('No JSON response')
def exact(s,n):
    b=bytearray()
    while len(b)<n:
        chunk=s.read(n-len(b))
        if not chunk: raise TimeoutError(f'Short capture: {len(b)}/{n}')
        b.extend(chunk)
    return bytes(b)
with serial.Serial(port,115200,timeout=3) as s, (out/'monitor.jsonl').open('w',encoding='utf-8') as log:
    s.reset_input_buffer();s.write(b'?\n')
    info=get_json(s)
    while info.get('kind')!='info':info=get_json(s)
    assert info['pins']==pins,info
    assert info['gpio_oe']==0,info
    print('PORT',port,'INFO',info,flush=True)
    log.write(json.dumps(info)+'\n')
    t=time.monotonic()+a.seconds
    while time.monotonic()<t:
        row=get_json(s)
        assert row.get('gpio_oe',0)==0,row
        log.write(json.dumps(row)+'\n');log.flush()
        print(row,flush=True)
    for i,rate in enumerate(a.capture):
        s.write(('%s %d 32768\n'%('u' if a.uart_trigger else ('b' if a.packed else 'c'),rate)).encode())
        h=get_json(s)
        while h.get('kind')!='capture':
            if 'error' in h:raise RuntimeError(h)
            h=get_json(s)
        assert h['gpio_oe']==0,h
        raw=exact(s,h['bytes']);end=get_json(s)
        assert end.get('kind')=='capture_end',end
        stem='capture_%02d_%dHz'%(i,rate)
        (out/(stem+'.bin')).write_bytes(raw)
        words=raw if h.get('format')=='u8' else struct.unpack('<%dI'%h['count'],raw)
        capture_pins=[pin for pin in pins if (h['mask']>>pin)&1]
        channels=[]
        for pin in capture_pins:
            v=[(x>>pin)&1 for x in words]
            edges=[j for j in range(1,len(v)) if v[j]!=v[j-1]]
            runs=[b-a for a,b in zip([0]+edges,edges+[len(v)])]
            channels.append({'gpio':pin,'first':v[0],'last':v[-1],'ones':sum(v),
              'transitions':len(edges),'min_run_samples':min(runs),'max_run_samples':max(runs),
              'first_edge_samples':edges[:32]})
        h.update(sha256=hashlib.sha256(raw).hexdigest(),channels=channels)
        (out/(stem+'.json')).write_text(json.dumps(h,indent=2),encoding='utf-8')
        with (out/(stem+'.vcd')).open('w',encoding='ascii') as f:
            f.write('$timescale 1 ns $end\n$scope module MRV308 $end\n')
            for idx,pin in enumerate(capture_pins):f.write('$var wire 1 %s GP%d $end\n'%(chr(33+idx),pin))
            f.write('$upscope $end\n$enddefinitions $end\n')
            last=None
            for j,word in enumerate(words):
                word &=h['mask']
                if last==word:continue
                f.write('#%d\n'%round(j*1e9/rate))
                for idx,pin in enumerate(capture_pins):
                    if last is None or ((last^word)>>pin)&1:f.write('%d%s\n'%((word>>pin)&1,chr(33+idx)))
                last=word
        print(stem,[(x['gpio'],x['first'],x['transitions']) for x in channels],flush=True)
    if a.analog:
        s.write(b'a\n');row=get_json(s)
        while row.get('kind')!='adc28':row=get_json(s)
        row['valid']=not (row.get('adc_cs',0)&0x600)
        if row['valid']:row['mean_V_assuming_3V3_reference']=row['sum']/row['count']/4095*3.3
        (out/'adc28.json').write_text(json.dumps(row,indent=2),encoding='utf-8');print(row,flush=True)
