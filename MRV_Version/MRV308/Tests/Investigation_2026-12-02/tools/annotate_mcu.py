from pathlib import Path
import re,struct,json,collections
base=Path(__file__).resolve().parents[1]
backups = base.parents[1]/'Programming/Backups/original'
blob=(backups/'extracted_firmware/MRV308_MCU_V1.1.3.0_payload.bin').read_bytes();origin=0x08000d00
src=base/'analysis/MCU_V1.1.3.0_application_08000D00_disassembly.txt'
lines=src.read_text(encoding='utf-8-sig').splitlines();annotated=[];refs=[];calls=[]
names={0x48000000:'GPIOA',0x48000400:'GPIOB',0x48001400:'GPIOF',0x40013000:'SPI0',0x40003800:'SPI1',0x40013800:'USART0',0x40004400:'USART1',0x40021000:'RCU',0xe000ed08:'SCB_VTOR',0x40022000:'FMC',0x1ffff800:'OPTION_BYTES'}
for line in lines:
    addr=re.match(r'\s*([0-9a-f]{7,8}):',line)
    if addr:
        address=int(addr[1],16)
        m=re.search(r'\bldr(?:\.w)?\s+\w+, \[pc,.*@ \(0x([0-9a-f]+)\)',line)
        if m:
            literal=int(m[1],16);off=literal-origin
            if 0<=off<=len(blob)-4:
                value=struct.unpack_from('<I',blob,off)[0]
                line+=' ; literal_value=0x%08x %s'%(value,names.get(value,''))
                refs.append({'instruction':hex(address),'literal_address':hex(literal),'value':hex(value),'name':names.get(value,'')})
        c=re.search(r'\bbl(?:\.w)?\s+0x([0-9a-f]+)',line)
        if c:calls.append({'from':hex(address),'to':hex(int(c[1],16))})
    annotated.append(line)
(base/'analysis/MCU_annotated_disassembly.txt').write_text('\n'.join(annotated),encoding='utf-8')
(base/'analysis/MCU_literal_references.json').write_text(json.dumps(refs,indent=2),encoding='utf-8')
(base/'analysis/MCU_call_graph_edges.json').write_text(json.dumps(calls,indent=2),encoding='utf-8')
summary={'application_origin':hex(origin),'payload_bytes':len(blob),'end_exclusive':hex(origin+len(blob)),
 'initial_sp':hex(struct.unpack_from('<I',blob)[0]),'reset_vector':hex(struct.unpack_from('<I',blob,4)[0]),
 'reset_handler_file_offset':'0x170','default_handler_file_offset':'0x18a','default_handler_address':'0x08000e8a',
 'reset_handler_bytes':blob[0x170:0x178].hex(),'default_handler_bytes':blob[0x18a:0x18c].hex(),
 'reset_calls_system_init':'0x08004ec8','c_runtime_entry':'0x08000e5a',
 'resident_bootloader_range_not_backed_up':'0x08000000..0x08000cff',
 'peripheral_literal_references':[r for r in refs if r['name']],
 'direct_call_edges':len(calls),'function_call_targets':len(set(x['to'] for x in calls)),
 'warning':'This is an external update application image, not a direct internal Flash backup. Do not write it at 0x08000000 or assume resident bootloader/option bytes were saved.'}
(base/'analysis/MCU_application_analysis.json').write_text(json.dumps(summary,indent=2),encoding='utf-8')
print(json.dumps({k:v for k,v in summary.items() if k!='peripheral_literal_references'},indent=2))
for lo,hi in [(0x080066f0,0x080067ac),(0x08006994,0x08006ae4),(0x08004f54,0x080051b8)]:
    print('\nREGION',hex(lo),hex(hi))
    for line in annotated:
        m=re.match(r'\s*([0-9a-f]{7,8}):',line)
        if m and lo<=int(m[1],16)<hi:print(line)
