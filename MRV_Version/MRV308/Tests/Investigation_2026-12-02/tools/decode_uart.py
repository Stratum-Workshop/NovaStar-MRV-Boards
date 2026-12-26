from pathlib import Path
import json,collections,statistics
base=Path(__file__).resolve().parents[1]
backups = base.parents[1]/'Programming/Backups/original'
out=base/'analysis'/'final_factory_boot_uart'
result=[]
def decode(v,spb):
    position=0;good=0;bad=0;data=[];starts=[]
    while position+10*spb<len(v):
        while position<len(v) and not(v[position]==0 and (position==0 or v[position-1]==1)):position+=1
        if position+10*spb>=len(v):break
        start=position
        if v[round(start+.5*spb)]!=0:position+=1;continue
        value=sum(v[round(start+(i+1.5)*spb)]<<i for i in range(8))
        stop=v[round(start+9.5*spb)]
        if stop:good+=1
        else:bad+=1
        starts.append(start);data.append(value);position=max(start+1,int(start+9.8*spb))
    return {'good_stop_bits':good,'bad_stop_bits':bad,'bytes_hex':bytes(data).hex(),
      'ascii':''.join(chr(x) if 32<=x<127 else '.' for x in data),'start_samples':starts}
for path in sorted(out.glob('capture*.json')):
    h=json.loads(path.read_text());w=path.with_suffix('.bin').read_bytes();v=[(x>>4)&1 for x in w]
    edges=[i for i in range(1,len(v)) if v[i]!=v[i-1]]
    runs=[b-a for a,b in zip([0]+edges,edges+[len(v)])]
    hist=dict(collections.Counter(runs).most_common(20));variants=[]
    for baud in [9600,19200,38400,57600,115200,115385,125000,128000,230400,250000,460800,500000,921600,1000000]:
        d=decode(v,h['rate_hz']/baud);d['baud']=baud;variants.append(d)
    variants.sort(key=lambda d:(d['bad_stop_bits']/max(1,d['good_stop_bits']+d['bad_stop_bits']),-d['good_stop_bits']))
    row={'capture':path.stem,'pin':4,'signal':'J6(6), U5 PA9, candidate USART0_TX','run_length_samples_histogram':hist,'baud_candidates':variants[:6]}
    result.append(row)
(out/'uart_decode.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
for row in result:
    best=row['baud_candidates'][0];raw=bytes.fromhex(best['bytes_hex'])
    print(row['capture'],'baud',best['baud'],'bytes',len(raw),'bad_stops',best['bad_stop_bits'],'hex',raw.hex(),
          'tail_le',int.from_bytes(raw[-2:],'little'),'sum_all',sum(raw[:-2]),'sum_after_sync',sum(raw[2:-2]))
