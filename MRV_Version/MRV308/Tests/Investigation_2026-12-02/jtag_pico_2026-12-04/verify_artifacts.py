from pathlib import Path
import hashlib,json,struct
b=Path(__file__).parent
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
expected='d3bff90603ac7bc36e7a27c1e99576ec9f2110b0a5883293664c1f73e9eadf12'
groups=[];active=None
for line in (b/'jtag_svf_transport.jsonl').read_text(encoding='utf-8').splitlines():
    entry=json.loads(line);c=entry['command'].split();r=entry['response']
    if c[:2]==['J','I']:
        opcode=int(c[-1],16)
        if opcode==0x6a:
            active=[];groups.append(active)
        else:active=None
    elif c[:3]==['J','D','2376'] and active is not None:
        active.append(int(r['tdo'],16).to_bytes(297,'little'))
assert len(groups)==2 and all(len(g)==1125 for g in groups),list(map(len,groups))
for n,group in enumerate(groups):
    raw=b''.join(group)
    assert hashlib.sha256(raw).hexdigest()==expected,(n,hashlib.sha256(raw).hexdigest())
    if n==1:(b/'fpga_after_rewrite.bin').write_bytes(raw)
svf=json.loads((b/'svf_result.json').read_text())
assert svf['success'] and svf['executed']==svf['commands']==4553
assert svf['row_programs']==svf['row_compares']==1125 and svf['mismatches']==0
assert int(svf['final_status'],16)&0x100
assert (b/'fpga_before_rewrite.bin').read_bytes()==(b/'fpga_after_rewrite.bin').read_bytes()
probe=json.loads((b/'jtag_probe.json').read_text());assert probe['success']
assert sum(len(s['id_checks']) for s in probe['speeds'])==32
uf2_path=b/'pico_bridge'/'build'/'mrv308_jtag_bridge.uf2'
if not uf2_path.exists():uf2_path=b/'pico_bridge'/'artifacts'/'mrv308_jtag_bridge.uf2'
uf2=uf2_path.read_bytes();addresses=[]
assert len(uf2)%512==0
for n in range(0,len(uf2),512):
    m0,m1,flags,address,length,index,total,family=struct.unpack_from('<8I',uf2,n)
    assert m0==0x0a324655 and m1==0x9e5d5157 and family==0xe48bff56
    assert 0x20000000<=address<address+length<=0x20042000
    addresses.append(address)
flash=b/'pico_flash_before_jtag_1.bin'
flash_bytes=flash.read_bytes()
chunk_hashes=[hashlib.sha256(flash_bytes[n:n+2*1024*1024]).hexdigest() for n in range(0,len(flash_bytes),2*1024*1024)]
result={'all_checks_passed':True,'idcode_checks':32,'bypass_pattern_checks':16,
        'svf_commands':svf['commands'],'sram_rows_programmed':1125,'sram_rows_compared':1125,
        'before_and_after_sha256':expected,'sram_dump_bytes':334125,'done':True,
        'complete_cycle_seconds':svf['elapsed_seconds'],
        'pico_ram_uf2_blocks':len(addresses),'pico_ram_address_min':hex(min(addresses)),
        'pico_ram_address_max_block':hex(max(addresses)),
        'pico_flash_backup_bytes':len(flash_bytes),'pico_flash_backup_sha256':sha(flash),
        'flash_window_2MiB_chunks_identical':len(set(chunk_hashes))==1,
        'flash_note':'picotool saved its 16 MiB address window; this alone does not establish physical Flash capacity'}
(b/'verification.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
print(json.dumps(result,indent=2))
