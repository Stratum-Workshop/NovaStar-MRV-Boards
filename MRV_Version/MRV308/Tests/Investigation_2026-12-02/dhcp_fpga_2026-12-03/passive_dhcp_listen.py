import socket,select,time,json,datetime
from pathlib import Path
b=Path(__file__).parent
socks=[]
for port in [67,68]:
 try:
  s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
  s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)
  s.bind(('0.0.0.0',port));socks.append(s)
  print('PASSIVE_LISTEN',s.getsockname(),flush=True)
 except OSError as e: print('LISTEN_FAILED',port,str(e),flush=True)
end=time.monotonic()+22
with (b/'passive_dhcp_pc.jsonl').open('a') as f:
 while socks and time.monotonic()<end:
  ready,_,_=select.select(socks,[],[],min(1,max(0,end-time.monotonic())))
  for s in ready:
   data,peer=s.recvfrom(65535)
   if len(data)<240 or data[28:34]!=bytes.fromhex('024d52560308'):continue
   r={'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'listen_port':s.getsockname()[1],'peer':peer,'bytes':len(data),'payload_hex':data.hex()}
   print(json.dumps(r),flush=True);f.write(json.dumps(r)+'\n');f.flush()
for s in socks:s.close()
print('PASSIVE_LISTEN_FINISHED_NO_PACKETS_SENT',flush=True)
