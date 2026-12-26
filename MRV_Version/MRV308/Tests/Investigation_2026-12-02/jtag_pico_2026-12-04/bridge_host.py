from pathlib import Path
import argparse,json,time,struct,ipaddress,datetime
import serial
from serial.tools.list_ports import comports
b=Path(__file__).parent
parser=argparse.ArgumentParser();parser.add_argument('action',choices=['info','prepare','watch','release','halt','phy','capture_rx','capture_tx']);parser.add_argument('--seconds',type=int,default=60);parser.add_argument('--log',default='hardware_bridge.jsonl')
parser.add_argument('--phy',type=int,default=2);parser.add_argument('--page',default='0');parser.add_argument('--reg',default='0');parser.add_argument('--value');args=parser.parse_args()
ports=[p.device for p in comports() if p.vid==0x2e8a and p.serial_number=='EEEEEEEEEEEEEEEE'];assert len(ports)==1,ports
with (b/args.log).open('a',encoding='utf-8') as log,serial.Serial(ports[0],115200,timeout=12) as s:
 def get():
  while True:
   raw=s.readline()
   if not raw:raise TimeoutError('Pico timeout; reset is deliberately held after successful prepare')
   if raw.strip():
    r=json.loads(raw);log.write(json.dumps({'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'response':r})+'\n');log.flush();return r
 def cmd(c):s.write((c+'\n').encode());return get()
 s.reset_input_buffer();info=cmd('?');print(info,flush=True);assert info['version'] in ['bridge-3.1','bridge-4.0','bridge-5.0','bridge-6.0']
 if args.action=='prepare':
  try:
   r=cmd('p 10 11 1000 1 0 1 0 1');print(r,flush=True);assert r['stable_arm_dpidr']
   s.write(b'i\n');print(get(),flush=True);print(get(),flush=True)
   s.write(b'e\n')
   while True:
    r=get();print(r,flush=True)
    if r.get('kind')=='prepared':assert r['success'] and r['mcu_reset_held'];break
    if 'error' in r:raise RuntimeError(r)
  except Exception:
   print('CLEANUP',cmd('z'),flush=True);raise
 elif args.action=='watch':
  stop=time.monotonic()+args.seconds;seen_bound=0
  while time.monotonic()<stop:
   r=cmd('r')
   if 'hex' in r:
    raw=bytes.fromhex(r['hex'])
    if raw[:4]==b'MRV3':
     names=['ip','mask','gateway','server','lease_seconds','discovers','offers','acks','udp_rx','udp_tx','rx0_frames','rx1_frames','tx_frames','rx0_bad_fcs','rx1_bad_fcs','arp_failures','uptime_seconds']
     vals=struct.unpack('!17I',raw[16:84]);decoded=dict(zip(names,vals))
     for name in ['ip','mask','gateway','server']:decoded[name]=str(ipaddress.IPv4Address(decoded[name]))
     decoded.update(bound=bool(raw[4]&1),rx_port=raw[5],state=raw[6],mac=raw[8:14].hex(':'))
     print(json.dumps(decoded),flush=True);log.write(json.dumps({'decoded':decoded})+'\n');log.flush()
     if decoded['bound']:
      assert decoded['ip']!='0.0.0.0';seen_bound+=1
      (b/'leased_address.json').write_text(json.dumps(decoded,indent=2),encoding='utf-8')
      if seen_bound>=3:break
    else:print('NO_FPGA_SIGNATURE',raw[:16].hex(),flush=True)
   else:print(r,flush=True)
   time.sleep(1)
 elif args.action in ['halt','phy']:
  if args.action=='halt':s.write(b'h\n');kind='mdio_halted'
  else:
   c='j {} {} {}'.format(args.phy,args.page,args.reg)
   if args.value is not None:c+=' '+args.value
   s.write((c+'\n').encode());kind='phy_access'
  while True:
   r=get();print(r,flush=True)
   if 'error' in r:raise RuntimeError(r)
   if r.get('kind')==kind:assert r['success'];break
 elif args.action.startswith('capture_'):
  tx=args.action=='capture_tx';r=cmd('ct' if tx else 'cr');assert r.get('kind')=='fpga_capture',r
  raw=bytes.fromhex(r['hex']);assert raw[:4]==(b'MTC4' if tx else b'MRC4'),raw[:16]
  n=int.from_bytes(raw[4:6],'big');assert n<=512
  packet=raw[16:16+n];stem='hardware_capture_{}_{}'.format('tx' if tx else 'rx',datetime.datetime.now().strftime('%Y%m%d_%H%M%S'))
  (b/(stem+'.bin')).write_bytes(packet)
  summary={'tx':tx,'length':n,'frames':int.from_bytes(raw[8:12],'big'),'file':stem+'.bin','hex':packet.hex()}
  (b/(stem+'.json')).write_text(json.dumps(summary,indent=2));print(json.dumps(summary),flush=True)
 elif args.action=='release':
  s.write(b'z\n')
  while True:
   r=get();print(r,flush=True)
   if r.get('kind')=='released_stock_mcu':break

