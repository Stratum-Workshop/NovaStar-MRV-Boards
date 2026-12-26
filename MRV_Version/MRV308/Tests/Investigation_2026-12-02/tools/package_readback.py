"""Package twice-read FPGA SRAM, retaining scan ordering and no vendor-file claims."""
from pathlib import Path
import re,json,hashlib,collections,csv
base=Path(__file__).resolve().parents[3]
out=base/'Tests/Investigation_2026-12-02';d=base/'Programming/Backups/original'
a=(d/'fpga_sram_isc_attempt.hex').read_text().split()
b=(d/'fpga_sram_isc_repeat.hex').read_text().split()
assert len(a)==len(b)==1125 and a==b
assert all(len(x)==594 for x in a)
raw=b''.join(int(x,16).to_bytes(297,'little') for x in a)
(d/'fpga_original_sram_1125x2376_lsbfirst.bin').write_bytes(raw)
template=(base/'Programming/SVF_OpenOCD_Test/mrv308_sram_test.svf').read_text()
split=template.index('!VERIFY FUSE MAP')
program,verify=template[:split],template[split:]
pr=re.findall(r'SDR\s+2376\s+TDI\s*\(([0-9A-Fa-f]+)\)',program)
vr=re.findall(r'SDR\s+2376\s+TDI\s*\([0-9A-Fa-f]+\)\s*TDO\s*\(([0-9A-Fa-f]+)\)',verify)
assert len(pr)==len(vr)==1125
assert [x.lower() for x in pr]==[x.lower() for x in vr], 'Template read/write mapping differs'
index=iter(a)
program=re.sub(r'(SDR\s+2376\s+TDI\s*\()([0-9A-Fa-f]+)(\))',lambda m:m[1]+next(index)+m[3],program)
index=iter(a)
verify=re.sub(r'(SDR\s+2376\s+TDI\s*\([0-9A-Fa-f]+\)\s*TDO\s*\()([0-9A-Fa-f]+)(\))',lambda m:m[1]+next(index)+m[3],verify)
restoration='! UNTESTED RESTORATION CANDIDATE. Original SRAM readback, not external Flash or eFuse.\n! Based on the supplied proven SRAM-only sequence; original runtime behavior has not been restored by this candidate yet.\n'+program+verify
(d/'fpga_original_sram_restore_UNTESTED.svf').write_text(restoration,encoding='ascii')
summary={'rows':1125,'bits_per_row':2376,'bits':2673000,'bytes':len(raw),
 'two_independent_reads_equal':True,'unique_rows':len(set(a)),'nonzero_rows':sum(int(x,16)!=0 for x in a),
 'raw_encoding':'row order 0..1124; each scan field integer encoded in 297 little-endian bytes; byte bit0 shifts first',
 'raw_sha256':hashlib.sha256(raw).hexdigest(),
 'restore_svf_sha256':hashlib.sha256(restoration.encode('ascii')).hexdigest(),
 'restore_svf_hardware_tested':False,'external_flash_backed_up':False,'mcu_flash_backed_up':False,
 'matches_test_probe_rows':sum(x.lower()==y.lower() for x,y in zip(a,vr))}
(out/'analysis'/'fpga_backup_validation.json').write_text(json.dumps(summary,indent=2),encoding='utf-8')
print(json.dumps(summary,indent=2))

# Package pin identities are reusable. Dev-board peripheral labels in this HTML are NOT MRV308 nets.
html=(base/'Pinout/SL2-12E-8F256C_pinout.html').read_text(encoding='utf-8')
pinout=json.loads(re.search(r'const P = (\{.*\});',html).group(1))
m=json.loads((base/'Pinout/MRV308.fpgamap.json').read_text(encoding='utf-8-sig'))
with (base/'Pinout/fpga_measured_connections_with_package.csv').open('w',encoding='utf-8-sig',newline='') as f:
    w=csv.writer(f);w.writerow(['FPGA_ball','Package_function','Bank','Configuration_function','Other_endpoint','Status','Measured_note'])
    for c in m['Connections']:
        for side,other in [('From','To'),('To','From')]:
            if c[side]['Component']=='U1':
                ball=c[side]['Pin'];p=pinout.get(ball,{})
                w.writerow([ball,p.get('n'),p.get('bank'),p.get('cfg'),c[other]['Key'],c['Status'],c.get('Note','')])
