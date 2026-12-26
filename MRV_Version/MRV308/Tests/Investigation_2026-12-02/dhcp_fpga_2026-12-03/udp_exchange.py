# Run only AFTER the user confirms the VPN whitelist contains the actual DHCP IP.
import socket,serial,json,time,struct,ipaddress,datetime,secrets,argparse
from pathlib import Path
from serial.tools.list_ports import comports
b=Path(__file__).parent
p=argparse.ArgumentParser();p.add_argument('--whitelist-confirmed',action='store_true');p.add_argument('--interface',type=int);a=p.parse_args()
assert a.whitelist_confirmed,'User VPN whitelist confirmation required'
lease=json.loads((b/'leased_address.json').read_text());target=lease['ip'];assert target=='192.168.1.60'
names=['ip','mask','gateway','server','lease_seconds','discovers','offers','acks','udp_rx','udp_tx','rx0_frames','rx1_frames','tx_frames','rx0_bad_fcs','rx1_bad_fcs','arp_failures','uptime_seconds']
def status():
 port=[p.device for p in comports() if p.serial_number=='EEEEEEEEEEEEEEEE'][0]
 with serial.Serial(port,115200,timeout=10) as s:
  s.reset_input_buffer();s.write(b'r\n');r=json.loads(s.readline());raw=bytes.fromhex(r['hex']);assert raw[:4]==b'MRV3'
  d=dict(zip(names,struct.unpack('!17I',raw[16:84])));d['bound']=bool(raw[4]&1)
  for n in names[:4]:d[n]=str(ipaddress.IPv4Address(d[n]))
  return d
result={'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'target':target,'port':8080,'source_ip':'192.168.1.32','interface_index':a.interface,'whitelist_confirmed':True,'tests':[]}
try:
 result['before']=status();assert result['before']['bound'] and result['before']['ip']==target
 with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as s:
  s.bind(('192.168.1.32',0))
  if a.interface is not None:s.setsockopt(socket.IPPROTO_IP,31,socket.htonl(a.interface))
  s.settimeout(2);result['local_socket']=s.getsockname()
  for n in [1,16,64,256,512]:
   for test in range(3):
    payload=secrets.token_bytes(n);passed=False
    for attempt in range(1,4):
     started=time.perf_counter();s.sendto(payload,(target,8080));deadline=time.monotonic()+2
     while time.monotonic()<deadline:
      s.settimeout(max(.01,deadline-time.monotonic()))
      try:data,peer=s.recvfrom(2048)
      except socket.timeout:break
      if peer==(target,8080) and data==payload:
       result['tests'].append({'bytes':n,'index':test,'attempt':attempt,'rtt_ms':round((time.perf_counter()-started)*1000,3),'exact_echo':True});passed=True;break
     if passed:break
    if not passed:raise RuntimeError('No matching UDP echo: {} bytes, test {}'.format(n,test))
    print('UDP_ECHO_OK',n,test,result['tests'][-1]['rtt_ms'],'ms',flush=True)
 result['after']=status();count=len(result['tests'])
 assert result['after']['udp_rx']-result['before']['udp_rx']>=count
 assert result['after']['udp_tx']-result['before']['udp_tx']>=count
 result['success']=True
except Exception as e:
 result['success']=False;result['error']=repr(e)
 try:result['after']=status()
 except Exception as e:result['status_error']=repr(e)
finally:
 (b/'hardware_udp_exchange.json').write_text(json.dumps(result,indent=2));print(json.dumps(result,indent=2),flush=True)
if not result['success']:raise SystemExit(1)
