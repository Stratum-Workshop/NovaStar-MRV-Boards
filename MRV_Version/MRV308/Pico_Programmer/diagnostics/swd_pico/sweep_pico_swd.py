"""Read-only SWD attach sweep on the two user-authorized GP10/GP11 permutations."""
import argparse,json,time,itertools,struct,hashlib
from pathlib import Path
import serial
from serial.tools.list_ports import comports
p=argparse.ArgumentParser();p.add_argument('--out',required=True);p.add_argument('--full',action='store_true');p.add_argument('--extended',action='store_true');a=p.parse_args()
out=Path(a.out);out.mkdir(parents=True,exist_ok=True)
ports=[p.device for p in comports() if p.vid==0x2e8a and p.serial_number=='EEEEEEEEEEEEEEEE']
if len(ports)!=1:raise SystemExit('SWD probe COM port ambiguous '+repr(ports))
records=[]
def get(s,timeout=15):
    end=time.monotonic()+timeout
    while time.monotonic()<end:
        raw=s.readline()
        if not raw.strip():continue
        try:return json.loads(raw)
        except Exception:print('NON_JSON',repr(raw[:150]),flush=True)
    raise TimeoutError('No complete JSON response')
def cmd(s,text):s.write((text+'\n').encode());return get(s)
def save():
    (out/'results.json').write_text(json.dumps(records,indent=2),encoding='utf-8')
with serial.Serial(ports[0],115200,timeout=3) as s, (out/'transcript.jsonl').open('w',encoding='utf-8') as log:
    def record(row):records.append(row);log.write(json.dumps(row)+'\n');log.flush()
    try:
        s.reset_input_buffer();info=cmd(s,'?');assert info.get('kind')=='swd_probe',info;record(info);print('INFO',info,flush=True)
        s.write(b's\n')
        for _ in range(3):row=get(s);record(row);print('PASSIVE',row,flush=True)
        settings=[]
        if a.extended:
            settings=list(itertools.product([(10,11),(11,10)],[1,10,100],[0,1,2,3],[0,1,2,3],[1,2,3,4],[0,1],[0,1]))
        elif a.full:
            settings=list(itertools.product([(10,11),(11,10)],[1,10,50,100,500,1000],[1,0,2,3],[0,1,3],[1],[0],[1]))
        else:
            settings=list(itertools.product([(10,11),(11,10)],[100,10,1000],[1,0],[0,1,3],[1],[0],[1]))
        found=None
        for index,((dio,clk),khz,method,reset,turn,phase,pull) in enumerate(settings):
            text='p %d %d %d %d %d %d %d %d'%(dio,clk,khz,method,reset,turn,phase,pull)
            row=cmd(s,text);record(row)
            print('TRY',index+1,'/',len(settings),'DIO',dio,'CLK',clk,'kHz',khz,'select',method,'reset',reset,'turn',turn,'phase',phase,'pull',pull,'ACK',row.get('ack'),'ID',row.get('data'),'NRST',row.get('nrst_before'),row.get('nrst_during'),'VALID',row.get('stable_arm_dpidr'),flush=True)
            if row.get('stable_arm_dpidr'):found=row;break
        if found:
            print('ARM_DPIDR_FOUND',found,flush=True)
            s.write(b'i\n');record(get(s));record(get(s));save()
            for name,address,count in [('cpuid',0xe000ed00,1),('fmc',0x40022000,9),('option_bytes',0x1ffff800,4),('flash_vectors',0x08000000,16),('application_vectors',0x08000d00,16)]:
                row=cmd(s,'m %08x %d'%(address,count));row['region']=name;record(row);print('MEMORY',row,flush=True)
            save()
            vector=next((x for x in records if x.get('region')=='flash_vectors'),{})
            if vector.get('completed')==16:
                hashes=[]
                for attempt in range(2):
                    path=out/('GD32F330_internal_flash_64KiB_read%d.bin'%(attempt+1));sha=hashlib.sha256()
                    with path.open('wb') as f:
                        for offset in range(0,65536,1024):
                            row=cmd(s,'m %08x 256'%(0x08000000+offset))
                            if row.get('completed')!=256:raise RuntimeError(('Incomplete Flash read',offset,row))
                            data=b''.join(struct.pack('<I',int(x,16)) for x in row['words']);f.write(data);sha.update(data)
                            if offset%8192==0:print('FLASH_READ',attempt+1,offset,'/ 65536',flush=True)
                    hashes.append(sha.hexdigest());print('FLASH_SHA256',attempt+1,hashes[-1],flush=True)
                result={'hashes':hashes,'equal':hashes[0]==hashes[1],'bytes':65536,'source':'direct SWD memory read 0x08000000'}
                (out/'flash_verification.json').write_text(json.dumps(result,indent=2));assert result['equal']
        else:print('NO_VALID_DPIDR',len(settings),'settings',flush=True)
    finally:
        try:record(cmd(s,'x'))
        finally:save()
