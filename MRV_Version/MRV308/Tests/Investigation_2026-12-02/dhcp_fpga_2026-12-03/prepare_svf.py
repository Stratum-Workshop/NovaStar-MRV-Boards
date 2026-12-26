from pathlib import Path
import re,json,hashlib
b=Path(__file__).parent
root=Path(__file__).resolve().parents[3]
back=root/'Programming/Backups/original'
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
assert sha(back/'mcu_pico_swd/GD32F330G8U6_internal_flash_08000000_64KiB_read1.bin')=='6850a8268442c693662cfc095342ca658df075f386da4674c356c5189ad03c33'
assert sha(back/'external_spi/external_spi_flash_read1.bin')=='01bf5f9a97ec14ca743f339b9cc7305a4a3415c7cb698959d1b5509861fe87c0'
assert (back/'fpga_original_sram_restore_VERIFIED.svf').exists()
assert sha(back/'fpga_original_sram_1125x2376_lsbfirst.bin')=='d3bff90603ac7bc36e7a27c1e99576ec9f2110b0a5883293664c1f73e9eadf12'
timing=(b/'build_pll25_final_console.txt').read_text()
assert 'BUILD_ALL_STEPS_COMPLETED' in timing
assert 'Bitstream generation total runtime' in timing
setup=int(re.findall(r'Setup WNS\s*=\s*(-?\d+)',timing)[-1]);hold=int(re.findall(r'Hold\s+WNS\s*=\s*(-?\d+)',timing)[-1])
assert setup>0 and hold>0 and 'No Constraint' not in timing
vendor=(b/'mrv308_ip_vendor.svf').read_text()
assert '!VERIFY FUSE MAP' in vendor
vprog,vverify=vendor.split('!VERIFY FUSE MAP',1)
rows=re.findall(r'SDR\s+2376\s+TDI\s*\(([0-9A-Fa-f]+)\)',vprog)
read_rows=re.findall(r'SDR\s+2376\s+TDI\s*\([0-9A-Fa-f]+\)\s*TDO\s*\(([0-9A-Fa-f]+)\)',vverify)
assert len(rows)==len(read_rows)==1125
assert [x.lower() for x in rows]==[x.lower() for x in read_rows]
assert all(len(x)==594 for x in rows)
template=(root/'SVF_OpenOCD_Test/mrv308_sram_test.svf').read_text()
program,verify=template.split('!VERIFY FUSE MAP',1)
for part in [program,verify]:assert len(re.findall(r'SDR\s+2376\s+TDI\s*\(',part))==1125
it=iter(rows)
program=re.sub(r'(SDR\s+2376\s+TDI\s*\()([0-9A-Fa-f]+)(\))',lambda m:m[1]+next(it)+m[3],program)
it=iter(rows)
verify=re.sub(r'(SDR\s+2376\s+TDI\s*\()([0-9A-Fa-f]+)(\))',lambda m:m[1]+next(it)+m[3],verify)
it=iter(rows)
verify=re.sub(r'(SDR\s+2376\s+TDI\s*\([0-9A-Fa-f]+\)\s*TDO\s*\()([0-9A-Fa-f]+)(\))',lambda m:m[1]+next(it)+m[3],verify)
svf='! MRV308 DHCP/IPv4/UDP test; SRAM only; full row comparison and DONE.\n'+program+'!VERIFY FUSE MAP'+verify
p=b/'mrv308_ip_sram_verified_sequence.svf';p.write_text(svf,encoding='ascii')
raw=b''.join(int(x,16).to_bytes(297,'little') for x in rows)
(b/'mrv308_ip_sram_rows.bin').write_bytes(raw)
summary={'target':'SL2-12E-8F256C','rows':1125,'bits_per_row':2376,'row_bytes':len(raw),'raw_sha256':hashlib.sha256(raw).hexdigest(),'svf_sha256':sha(p),'setup_wns_ps':setup,'hold_wns_ps':hold,'reference_clock_mhz':25,'mac_clock_mhz':125,'ip_clock_mhz':62.5,'volatile_sram_only':True,'hardware_programmed':False,'template':'SVF_OpenOCD_Test/mrv308_sram_test.svf','initial_control':'0x40000000, readable SRAM; same proven sequence as original backup restore'}
(b/'prepared_image.json').write_text(json.dumps(summary,indent=2))
print('SRAM_IMAGE_PREPARED',json.dumps(summary))
