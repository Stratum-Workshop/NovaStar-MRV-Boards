from pathlib import Path
import json,struct,hashlib,collections,re
base=Path(__file__).resolve().parents[3]/'Tests/Investigation_2026-12-02'
backups = base.parents[1]/'Programming/Backups/original'
source=base/'analysis/swd_pico_basic'
a=(source/'GD32F330_internal_flash_64KiB_read1.bin').read_bytes();b=(source/'GD32F330_internal_flash_64KiB_read2.bin').read_bytes()
assert len(a)==len(b)==65536 and a==b
out=backups/'mcu_pico_swd';out.mkdir(parents=True,exist_ok=True)
for i,data in enumerate([a,b],1):(out/('GD32F330G8U6_internal_flash_08000000_64KiB_read%d.bin'%i)).write_bytes(data)
app=(backups/'extracted_firmware/MRV308_MCU_V1.1.3.0_application_08000D00.bin').read_bytes()
same=a[0xd00:0xd00+len(app)]==app
assert same,'Direct internal application differs from external update payload'
(out/'MCU_resident_bootloader_08000000_0D00.bin').write_bytes(a[:0xd00])
(out/'MCU_application_08000D00_confirmed_internal.bin').write_bytes(a[0xd00:0xd00+len(app)])
registers=json.loads((out/'pin_tests_and_registers.json').read_text())
data={r['name']:r for r in registers if 'name' in r}
ob=bytes.fromhex(''.join(f'{int(x,16):08x}' for x in data['OPTION_BYTES']['words']))
spc=int(data['OPTION_BYTES']['words'][0],16)&255
status=int(data['FMC']['words'][7],16)
assert spc==0xa5 and ((status>>1)&3)==0 and not(status&1)
rom1=(out/'system_rom_1FFFEC00_read1.bin').read_bytes();rom2=(out/'system_rom_1FFFEC00_read2.bin').read_bytes();assert rom1==rom2
pin_tests=[r for r in registers if r.get('kind')=='probe']
summary={'direct_flash_bytes':len(a),'two_direct_reads_equal':True,'flash_sha256':hashlib.sha256(a).hexdigest(),
 'resident_bootloader_start':'0x08000000','resident_bootloader_bytes':0xd00,
 'bootloader_sha256':hashlib.sha256(a[:0xd00]).hexdigest(),
 'application_start':'0x08000D00','application_bytes':len(app),'application_matches_external_V1_1_3_0_exactly':same,
 'application_sha256':hashlib.sha256(app).hexdigest(),
 'msp_bootloader':hex(struct.unpack_from('<I',a)[0]),'reset_bootloader':hex(struct.unpack_from('<I',a,4)[0]),
 'msp_application':hex(struct.unpack_from('<I',a,0xd00)[0]),'reset_application':hex(struct.unpack_from('<I',a,0xd04)[0]),
 'dpidr':'0x2BA01477','cpuid':data['CPUID']['words'][0],'uid96_words':data['UID96']['words'],
 'fmc_pid':data['FMC_PID']['words'][0],'memory_density_word':data['DENSITY_F7E0']['words'][0],
 'flash_kib':int(data['DENSITY_F7E0']['words'][0],16)&65535,'sram_kib':int(data['DENSITY_F7E0']['words'][0],16)>>16,
 'option_spc':hex(spc),'fmc_obstat':hex(status),'read_protection_level':0,'read_protection_disabled':True,
 'system_rom_bytes':len(rom1),'system_rom_reads_equal':True,'system_rom_sha256':hashlib.sha256(rom1).hexdigest(),
 'pin_assignment':{'SWDIO':10,'SWCLK':11,'NRST':6},
 'inverse_assignment_tested':True,'inverse_assignment_valid_ids':sum(r['stable_arm_dpidr'] for r in pin_tests if r['dio']==11),
 'valid_nominal_khz':sorted({r['khz_nominal'] for r in pin_tests if r['dio']==10 and r['stable_arm_dpidr']}),
 'gpio_initial_snapshot_after_reset':'GPIO/peripheral values in pin_tests_and_registers were taken directly after reset; not yet evidence of steady application configuration',
 'flash_programming_performed':False,'target_memory_write_command_available':False}
(out/'MCU_backup_verified.json').write_text(json.dumps(summary,indent=2),encoding='utf-8')
print(json.dumps(summary,indent=2))
