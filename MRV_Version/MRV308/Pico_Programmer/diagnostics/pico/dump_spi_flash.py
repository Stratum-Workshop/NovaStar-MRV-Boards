"""Read-only adapter client. Requires physical MCU reset and high-Z FPGA."""
import serial,time,json,hashlib,argparse
from pathlib import Path
from serial.tools.list_ports import comports
p=argparse.ArgumentParser();p.add_argument('--out',required=True);p.add_argument('--id-only',action='store_true');a=p.parse_args()
out=Path(a.out);out.mkdir(parents=True,exist_ok=True)
ports=[p.device for p in comports() if p.vid==0x2e8a and p.serial_number=='EEEEEEEEEEEEEEEE']
if len(ports)!=1:raise SystemExit('Ambiguous adapter ports '+repr(ports))
def get_json(s):
    while True:
        line=s.readline()
        if not line:raise TimeoutError('No response')
        if line.strip():return json.loads(line)
def read_exact(s,n):
    b=bytearray()
    while len(b)<n:
        x=s.read(n-len(b))
        if not x:raise TimeoutError('Short read')
        b.extend(x)
    return bytes(b)
with serial.Serial(ports[0],115200,timeout=10) as s:
    s.reset_input_buffer();s.write(b'?\n');info=get_json(s);assert info['kind']=='flash_adapter',info;print(info,flush=True)
    ids=[]
    for _ in range(3):s.write(b'j\n');ids.append(get_json(s))
    (out/'jedec_identification.json').write_text(json.dumps(ids,indent=2),encoding='utf-8');print(ids,flush=True)
    assert len({x['jedec'] for x in ids})==1,'JEDEC reads not repeatable'
    identity=bytes.fromhex(ids[0]['jedec'])
    assert identity[0] not in [0,255] and 0x14<=identity[2]<=0x18,'Invalid or unexpected JEDEC ID'
    assert all(not x['status']&1 for x in ids),'Flash BUSY'
    if a.id_only:raise SystemExit(0)
    size=1<<identity[2];assert size<=0x1000000
    hashes=[]
    for attempt in range(2):
        path=out/('external_spi_flash_read%d.bin'%(attempt+1));sha=hashlib.sha256();start=time.time()
        with path.open('wb') as f:
            for address in range(0,size,4096):
                count=min(4096,size-address);s.write(('r %06x %d\n'%(address,count)).encode());h=get_json(s)
                assert h['kind']=='flash_read' and h['address']==address and h['bytes']==count and h['gpio_oe_after']==0,h
                data=read_exact(s,count);tail=get_json(s);assert tail['kind']=='flash_end',tail
                f.write(data);sha.update(data)
                if address%262144==0:print('READ',attempt+1,address,'/',size,'elapsed',round(time.time()-start,1),flush=True)
        hashes.append(sha.hexdigest());print('READ_COMPLETE',attempt+1,size,hashes[-1],flush=True)
    result={'jedec':ids[0]['jedec'],'size':size,'sha256_reads':hashes,'two_reads_equal':hashes[0]==hashes[1]}
    (out/'verification.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
    assert result['two_reads_equal'],'Full Flash reads differ'
