from pathlib import Path
import json,struct,hashlib,re
base=Path(__file__).resolve().parents[1]
backups = base.parents[1]/'Programming/Backups/original'
b=(backups/'external_spi'/'external_spi_flash_read1.bin').read_bytes()
out=backups/'extracted_firmware';out.mkdir(parents=True,exist_ok=True)
result=[]
for off,name in [(0x1000,'MRV308_FPGA_V4.5.2.1'),(0x81000,'MRV308_FPGA_V4.5.2.0'),(0x101000,'MRV308_MCU_V1.1.3.0')]:
    length=struct.unpack_from('<I',b,off)[0];header=b[off:off+256];payload=b[off+256:off+256+length]
    assert 0<length<0x80000
    (out/(name+'_package_header.bin')).write_bytes(header)
    (out/(name+'_payload.bin')).write_bytes(payload)
    (out/(name+'_package.bin')).write_bytes(header+payload)
    meta={'name':name,'flash_package_offset_hex':hex(off),'flash_payload_offset_hex':hex(off+256),
      'declared_length':length,'declared_length_interpretation':'candidate payload length from little-endian first header word; raw sector region also preserved',
      'header_hex':header.hex(),'payload_sha256':hashlib.sha256(payload).hexdigest(),
      'description':header[8:].split(b'\0')[0].decode('ascii',errors='replace')}
    if 'FPGA' in name:
        parts=payload[2:].split(b'\0',13)
        text=[]
        for field in payload[2:].split(b'\0'):
            if field and all(32<=x<127 for x in field):text.append(field.decode('ascii'))
            else:break
        meta['bitstream_header_fields']=text
        (out/(name+'_bitstream_header.txt')).write_text('\n'.join(text),encoding='utf-8')
    else:
        meta['initial_sp'],meta['reset_vector']=map(hex,struct.unpack_from('<II',payload))
        # Preserve sector-aligned storage as distinct evidence, not an MCU internal-memory read.
        (out/(name+'_stored_rounded_24KiB.bin')).write_bytes(b[off+256:off+256+0x6000])
    result.append(meta)
(out/'extraction_manifest.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
print(json.dumps(result,indent=2))
print('MCU declared tail',b[0x107060:0x107110].hex())
