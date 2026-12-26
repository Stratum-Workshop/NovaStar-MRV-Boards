import json,struct,zlib,ipaddress,sys
from pathlib import Path
b=Path(__file__).parent
p=Path(sys.argv[1]) if len(sys.argv)>1 else sorted(b.glob('offer_trigger_*.bin'))[-1]
d=p.read_bytes();r={'file':p.name,'raw_length':len(d)}
if d.startswith(b'\x55'*7+b'\xd5'):
 d=d[8:];r['fcs_ok']=zlib.crc32(d[:-4])==int.from_bytes(d[-4:],'little');d=d[:-4]
r.update(dst_mac=d[:6].hex(':'),src_mac=d[6:12].hex(':'),ethertype=d[12:14].hex())
if d[12:14]==b'\x08\x00':
 i=d[14:];ihl=(i[0]&15)*4;n=int.from_bytes(i[2:4],'big');i=i[:n]
 def cs(x):
  x+=b'\0'*(len(x)%2);v=sum(struct.unpack('!%dH'%(len(x)//2),x));v=(v&65535)+(v>>16);v=(v&65535)+(v>>16);return (~v)&65535
 r.update(src_ip=str(ipaddress.IPv4Address(i[12:16])),dst_ip=str(ipaddress.IPv4Address(i[16:20])),ip_checksum_ok=cs(i[:ihl])==0)
 if i[9]==17:
  u=i[ihl:];sp,dp,ln,ch=struct.unpack('!4H',u[:8]);r.update(src_port=sp,dst_port=dp,udp_checksum_ok=ch==0 or cs(i[12:20]+bytes([0,17])+ln.to_bytes(2,'big')+u[:ln])==0)
  if sp in [67,68] and dp in [67,68]:
   boot=u[8:ln];opts={};j=240
   while j<len(boot):
    opt=boot[j];j+=1
    if opt==255:break
    if opt==0:continue
    count=boot[j];j+=1;opts[str(opt)]=boot[j:j+count].hex();j+=count
   r.update(bootp_op=boot[0],xid=boot[4:8].hex(),yiaddr=str(ipaddress.IPv4Address(boot[16:20])),chaddr=boot[28:34].hex(':'),dhcp_options=opts)
print(json.dumps(r,indent=2));(p.with_suffix('.decoded.json')).write_text(json.dumps(r,indent=2))
