from pathlib import Path
import struct,zlib,sys
b=Path(__file__).parent
board=bytes.fromhex('024d52560308');server=bytes.fromhex('021122334455');pc=bytes.fromhex('00d861d85744')
def ip(s):return bytes(map(int,s.split('.')))
def checksum(data):
    if len(data)%2:data+=b'\0'
    s=sum(struct.unpack('!%dH'%(len(data)//2),data));s=(s&65535)+(s>>16);s=(s&65535)+(s>>16);return (~s)&65535
def eth(dst,src,typ,payload):
    d=dst+src+struct.pack('!H',typ)+payload;d=d.ljust(60,b'\0');return d+struct.pack('<I',zlib.crc32(d))
def udp(dst,src,sip,dip,sp,dp,data):
    u=struct.pack('!HHHH',sp,dp,8+len(data),0)+data
    hdr=struct.pack('!BBHHHBBH4s4s',0x45,0,20+len(u),1,0x4000,64,17,0,ip(sip),ip(dip))
    hdr=hdr[:10]+struct.pack('!H',checksum(hdr))+hdr[12:]
    return eth(dst,src,0x800,hdr+u)
def dhcp(mt):
    d=bytearray(300);d[:3]=bytes([2,1,6]);d[4:8]=bytes.fromhex('4d525631');d[16:20]=ip('192.168.1.200');d[28:34]=board;d[236:240]=bytes.fromhex('63825363')
    opts=bytes([53,1,mt,54,4])+ip('192.168.1.1')+bytes([1,4])+ip('255.255.255.0')+bytes([3,4])+ip('192.168.1.1')+bytes([51,4])+struct.pack('!I',3600)+bytes([255]);d[240:240+len(opts)]=opts
    return udp(b'\xff'*6,server,'192.168.1.1','255.255.255.255',67,68,bytes(d))
payload=bytes(((i*37)^0xa5)&255 for i in range(256))
if len(sys.argv)==1:
    frames={'offer':dhcp(2),'ack':dhcp(5),
     'arp':eth(b'\xff'*6,pc,0x806,struct.pack('!HHBBH',1,0x800,6,4,1)+pc+ip('192.168.1.32')+b'\0'*6+ip('192.168.1.200')),
     'udp':udp(board,pc,'192.168.1.32','192.168.1.200',34567,8080,payload)}
    for name,data in frames.items():
        (b/(name+'.hex')).write_text('\n'.join('%02x'%x for x in data)+'\n');print(name,len(data))
    bad=bytearray(frames['offer']);bad[-1]^=1
    (b/'bad_offer.hex').write_text('\n'.join('%02x'%x for x in bad)+'\n')
else:
    frames=[]
    for line in (b/'full_tx_frames.hex').read_text().splitlines():
        d=bytes.fromhex(line);assert d[:8]==b'\x55'*7+b'\xd5',d[:8].hex();d=d[8:]
        assert zlib.crc32(d[:-4])==int.from_bytes(d[-4:],'little'),'FCS'
        frames.append(d)
        if d[12:14]==b'\x08\x00':assert checksum(d[14:34])==0,'IPv4 checksum'
    assert len(frames)==4,len(frames)
    for i,typ in [(0,1),(1,3)]:
        d=frames[i];assert d[34:38]==struct.pack('!HH',68,67);assert d[42+242]==typ
    assert frames[2][12:14]==b'\x08\x06' and frames[2][20:22]==b'\0\2'
    d=frames[3];assert d[:6]==pc and d[34:38]==struct.pack('!HH',8080,34567)
    assert d[42:-4]==payload
    print('PASS_PACKET_BYTES: 4 correct Ethernet FCS; IPv4 checksums; DHCP DISCOVER/REQUEST; ARP reply; exact UDP echo payload')
