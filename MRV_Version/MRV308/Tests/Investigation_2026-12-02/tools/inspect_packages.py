from pathlib import Path
import struct
base=Path(__file__).resolve().parents[1]
backups = base.parents[1]/'Programming/Backups/original'
b=(backups/'external_spi'/'external_spi_flash_read1.bin').read_bytes()
for off in [0x1000,0x1100,0x81000,0x81100,0x100000,0x101000,0x101100,0x10f000,0x121000,0x130000]:
    print(hex(off),b[off:off+64].hex(),repr(b[off:off+128]))
    print('WORDS',[hex(x) for x in struct.unpack_from('<16I',b,off)])
print('FPGA_HEADER',repr(b[0x1100:0x1300]))
print('MCU_TAIL_LAST_NONFF',hex(max(i for i in range(0x101100,0x10f000) if b[i]!=255)))
print('FW_HEADERS_DIFFERENCES',[(i,b[0x1000+i],b[0x81000+i]) for i in range(256) if b[0x1000+i]!=b[0x81000+i]])
