import serial,socket,json,time,struct,datetime,ipaddress
from pathlib import Path
from serial.tools.list_ports import comports
b=Path(__file__).parent
names=['ip','mask','gateway','server','lease_seconds','discovers','offers','acks','udp_rx','udp_tx','rx0_frames','rx1_frames','tx_frames','rx0_bad_fcs','rx1_bad_fcs','arp_failures','uptime_seconds']
port=[p.device for p in comports() if p.serial_number=='EEEEEEEEEEEEEEEE'][0]
result={'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'source_ip':'192.168.1.32','target':'192.168.1.60','port':8080,'payload_bytes':512,'purpose':'controlled traffic and telemetry correlation; NOT an iperf or maximum-throughput test','samples':[]}
with serial.Serial(port,115200,timeout=10) as ser:
 def status(phase):
  ser.write(b'r\n');r=json.loads(ser.readline());raw=bytes.fromhex(r['hex']);assert raw[:4]==b'MRV3'
  d=dict(zip(names,struct.unpack('!17I',raw[16:84])));d.update(phase=phase,host_monotonic=time.monotonic(),bound=bool(raw[4]&1),rx_port=raw[5])
  for n in names[:4]:d[n]=str(ipaddress.IPv4Address(d[n]))
  result['samples'].append(d);print(json.dumps(d),flush=True);return d
 for _ in range(4):status('idle');time.sleep(1)
 before=status('before_controlled_traffic');assert before['bound'] and before['ip']==result['target']
 seq=0;ok=0;lost=0;rtts=[];start=time.monotonic();end=start+8;next_sample=start+1;next_slot=start
 with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as sock:
  sock.bind((result['source_ip'],0));sock.settimeout(.5)
  while time.monotonic()<end:
   prefix=struct.pack('!I',seq)+b'MRV308_TELEMETRY';payload=prefix+bytes((k*37+seq)&255 for k in range(512-len(prefix)));assert len(payload)==512
   t=time.perf_counter();sock.sendto(payload,(result['target'],8080))
   try:
    data,peer=sock.recvfrom(1024)
    if data==payload and peer==(result['target'],8080):ok+=1;rtts.append((time.perf_counter()-t)*1000)
    else:lost+=1
   except socket.timeout:lost+=1
   seq+=1
   if time.monotonic()>=next_sample:status('controlled_traffic');next_sample+=1
   next_slot=max(next_slot+.002,time.monotonic());time.sleep(max(0,next_slot-time.monotonic()))
 elapsed=time.monotonic()-start;after=status('after_controlled_traffic')
 result.update(sent=seq,exact_echoes=ok,failed_or_missing=lost,elapsed_s=elapsed,host_payload_tx_Mbps=seq*512*8/elapsed/1e6,host_payload_rx_Mbps=ok*512*8/elapsed/1e6,rtt_min_ms=min(rtts) if rtts else None,rtt_max_ms=max(rtts) if rtts else None,counter_delta={n:(after[n]-before[n])&0xffffffff for n in names[5:]},success=ok==seq and lost==0)
 result['counter_check']=result['counter_delta']['udp_rx']==ok and result['counter_delta']['udp_tx']==ok;result['success']=result['success'] and result['counter_check']
(b/'network_telemetry_test.json').write_text(json.dumps(result,indent=2));print(json.dumps({k:v for k,v in result.items() if k!='samples'},indent=2),flush=True)

