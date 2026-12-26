from pathlib import Path
import json,struct,hashlib,collections,math,re,csv
base=Path(__file__).resolve().parents[1]
backups = base.parents[1]/'Programming/Backups/original'
d=backups/'external_spi';a=(d/'external_spi_flash_read1.bin').read_bytes();b=(d/'external_spi_flash_read2.bin').read_bytes()
assert len(a)==len(b)==4194304 and a==b
out=base/'analysis'/'external_flash';out.mkdir(parents=True,exist_ok=True)
def entropy(data):
    c=collections.Counter(data);return -sum((n/len(data))*math.log2(n/len(data)) for n in c.values()) if data else 0
ranges=[];start=None;sectors=[]
for off in range(0,len(a),4096):
    x=a[off:off+4096];used=any(b!=255 for b in x)
    sectors.append({'offset':off,'non_ff':sum(b!=255 for b in x),'non_zero':sum(b!=0 for b in x),'entropy':entropy(x)})
    if used and start is None:start=off
    if not used and start is not None:ranges.append((start,off));start=None
if start is not None:ranges.append((start,len(a)))
with (out/'sector_statistics.csv').open('w',encoding='utf-8-sig',newline='') as f:
    w=csv.DictWriter(f,fieldnames=list(sectors[0]));w.writeheader();w.writerows(sectors)
strings=[]
for match in re.finditer(rb'[ -~]{6,}',a):strings.append({'offset':match.start(),'text':match.group().decode('ascii')})
(out/'ascii_strings.json').write_text(json.dumps(strings,indent=2),encoding='utf-8')
markers={}
for name,sig in [('XIST_SYNC',bytes.fromhex('ffffbdb3')),('XIST_SYNC_BYTE_BITS_REVERSED',bytes.fromhex('ffffbdcd')),('ARM_CORTEXM_SP_8KB',bytes.fromhex('00200020')),('ZIP',b'PK\x03\x04'),('GZIP',b'\x1f\x8b\x08'),('PNG',b'\x89PNG\r\n\x1a\n'),('XIST_ASCII',b'XIST ASCII'),('NovaStar',b'Nova'),('MRV308',b'MRV308')]:
    positions=[];s=0
    while True:
        pos=a.find(sig,s)
        if pos<0:break
        positions.append(pos);s=pos+1
    markers[name]=positions[:1000]
vectors=[]
for off in range(0,len(a)-256,4):
    sp,reset=struct.unpack_from('<II',a,off)
    if 0x20000000<=sp<=0x20008000 and sp%8==0 and reset&1 and 0x08000000<=reset<0x08040000:
        table=struct.unpack_from('<32I',a,off)
        valid=sum(x==0 or (x&1 and 0x08000000<=x<0x08040000) for x in table[1:])
        if valid>=20:
            item={'offset':off,'initial_sp':hex(sp),'reset_vector':hex(reset),'valid_of_31_vectors':valid,'vectors_hex':[hex(x) for x in table]}
            vectors.append(item)
            if off+65536<=len(a):(out/('MCU_IMAGE_CANDIDATE_flash_offset_%06x_64KiB.bin'%off)).write_bytes(a[off:off+65536])

# Search original config rows in all meaningful byte / bit order combinations.
rows=(backups/'fpga_sram_isc_attempt.hex').read_text().split()
bitrev=bytes(int(format(i,'08b')[::-1],2) for i in range(256))
matches=[]
for i,row in enumerate(rows):
    x=int(row,16).to_bytes(297,'little')
    if len(set(x))<6:continue
    for kind,pattern in [('lsb_bytes',x),('msb_bytes',x[::-1]),('lsb_bytes_bits_reversed',x.translate(bitrev)),('msb_bytes_bits_reversed',x[::-1].translate(bitrev))]:
        pos=a.find(pattern)
        if pos>=0:matches.append({'row':i,'transform':kind,'flash_offset':pos})
summary={'bytes':len(a),'two_full_reads_equal':True,'sha256':hashlib.sha256(a).hexdigest(),
  'entropy_bits_per_byte':entropy(a),'non_ff_bytes':sum(x!=255 for x in a),
  'first_256_hex':a[:256].hex(),'last_non_ff':max((i for i,x in enumerate(a) if x!=255),default=-1),
  'non_ff_sector_ranges':[{'start_hex':hex(s),'end_exclusive_hex':hex(e),'bytes':e-s} for s,e in ranges],
  'ascii_string_count':len(strings),'interesting_strings':[x for x in strings if any(y in x['text'].lower() for y in ['nov','mrv','gd32','version','ver.','201','202','http','fpga','mcu'])][:100],
  'marker_offsets':markers,'arm_vector_candidates':vectors,'fpga_row_matches':matches}
(out/'summary.json').write_text(json.dumps(summary,indent=2),encoding='utf-8')
print(json.dumps({k:v for k,v in summary.items() if k not in ['fpga_row_matches','marker_offsets']},indent=2));print('MARKERS',markers);print('FPGA_ROW_MATCH_COUNT',len(matches),'FIRST',matches[:20])
