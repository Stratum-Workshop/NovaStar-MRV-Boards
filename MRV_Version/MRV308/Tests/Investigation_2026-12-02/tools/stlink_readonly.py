"""ST-Link V2 USB diagnostics independent of an STM32 device database.
Only version/mode/voltage, SWD entry, debug reads and optional NRST pulse.
Protocol source: openocd-org/openocd src/jtag/drivers/stlink_usb.c.
No target memory writes, protection changes, erase or flash programming.
Run with 64-bit bundled Python for the 64-bit libusb DLL.
"""
import ctypes as C,struct,time,json,argparse,subprocess,os,sys
from pathlib import Path
_libusb = os.environ.get('MRV308_LIBUSB_DLL')
if not _libusb:
    raise RuntimeError('Set MRV308_LIBUSB_DLL to the 64-bit libusb-1.0.dll for your installation')
L=C.CDLL(_libusb)
L.libusb_init.argtypes=[C.POINTER(C.c_void_p)];L.libusb_init.restype=C.c_int
L.libusb_open_device_with_vid_pid.argtypes=[C.c_void_p,C.c_uint16,C.c_uint16];L.libusb_open_device_with_vid_pid.restype=C.c_void_p
L.libusb_claim_interface.argtypes=[C.c_void_p,C.c_int];L.libusb_claim_interface.restype=C.c_int
L.libusb_release_interface.argtypes=[C.c_void_p,C.c_int]
L.libusb_close.argtypes=[C.c_void_p];L.libusb_exit.argtypes=[C.c_void_p]
L.libusb_bulk_transfer.argtypes=[C.c_void_p,C.c_ubyte,C.c_void_p,C.c_int,C.POINTER(C.c_int),C.c_uint]
L.libusb_bulk_transfer.restype=C.c_int
class STLink:
    def __init__(self):
        self.ctx=C.c_void_p();assert L.libusb_init(C.byref(self.ctx))==0
        self.dev=L.libusb_open_device_with_vid_pid(self.ctx,0x0483,0x3748)
        if not self.dev:raise RuntimeError('ST-Link V2 USB open failed')
        r=L.libusb_claim_interface(self.dev,0)
        if r:raise RuntimeError('Claim interface failed '+str(r))
    def command(self,data,n):
        tx=C.create_string_buffer(bytes(data).ljust(16,b'\0'));num=C.c_int()
        r=L.libusb_bulk_transfer(self.dev,2,tx,16,C.byref(num),2000)
        if r or num.value!=16:raise RuntimeError(('USB write',r,num.value))
        if not n:return b''
        rx=C.create_string_buffer(n)
        r=L.libusb_bulk_transfer(self.dev,0x81,rx,n,C.byref(num),2000)
        if r or num.value!=n:raise RuntimeError(('USB read',r,num.value))
        return rx.raw
    def nrst(self,low):return self.command([0xf2,0x3c,0 if low else 1],2)
    def close(self):L.libusb_release_interface(self.dev,0);L.libusb_close(self.dev);L.libusb_exit(self.ctx)

if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('--reset-probe',action='store_true');p.add_argument('--out',required=True);a=p.parse_args()
    out=Path(a.out);out.mkdir(parents=True,exist_ok=True);records=[]
    def record(label,data):
        row={'t':time.time(),'label':label,'hex':data.hex()};records.append(row);print(row,flush=True);return data
    s=STLink();proc=None
    try:
        record('VERSION',s.command([0xf1],6));record('MODE',s.command([0xf5],2));record('VOLTAGE_RAW',s.command([0xf7],8))
        if a.reset_probe:
            script=Path(__file__).with_name('capture_v2.py')
            proc=subprocess.Popen([sys.executable,'-X','utf8',str(script),'--out',str(out/'pico_nrst_monitor'),'--seconds','7'],stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
            time.sleep(2);record('NRST_LOW',s.nrst(True));time.sleep(.1)
        entered=record('ENTER_SWD',s.command([0xf2,0x30,0xa3],2))
        if entered[0]==0x80:
            record('DP_IDCODE',s.command([0xf2,0x45,0xff,0xff,0,0],8))
            record('CORE_ID',s.command([0xf2,0x31],12))
            for label,address in [('CPUID',0xe000ed00),('GD32_FMC_OBSTAT',0x4002201c),('GD32_FLASH_VECTOR',0x08000000)]:
                record(label,s.command(bytes([0xf2,0x36])+struct.pack('<I',address),8))
        if a.reset_probe:time.sleep(2)
    finally:
        try:record('NRST_RELEASE',s.nrst(False))
        finally:s.close()
        if proc:
            b=proc.communicate(timeout=15)[0];(out/'pico_nrst_monitor_console.txt').write_bytes(b);print(b.decode('utf-8',errors='replace'))
        (out/'stlink_raw_diagnostics.json').write_text(json.dumps(records,indent=2),encoding='utf-8')
