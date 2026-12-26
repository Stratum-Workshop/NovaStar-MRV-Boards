#include <windows.h>
#include <stdint.h>
#include <stdio.h>

/* Minimal libftdi ABI bridge for the OpenOCD USB-Blaster driver.
 * Uses the installed Altera D2XX driver without changing system drivers.
 * Only the USB-Blaster libftdi calls imported by this OpenOCD are exported.
 */
typedef struct { void *usb_ctx; HANDLE usb_dev; int read_timeout; int write_timeout; } Context;
static HMODULE mod;
static char err[128] = "Altera D2XX bridge";
typedef ULONG (WINAPI *FOPEN)(int,HANDLE*);
typedef ULONG (WINAPI *FH)(HANDLE);
typedef ULONG (WINAPI *FD)(HANDLE,DWORD);
typedef ULONG (WINAPI *FIO)(HANDLE,void*,DWORD,DWORD*);
typedef ULONG (WINAPI *FT)(HANDLE,DWORD,DWORD);
typedef ULONG (WINAPI *FL)(HANDLE,UCHAR);
typedef ULONG (WINAPI *FGL)(HANDLE,UCHAR*);
typedef ULONG (WINAPI *FB)(HANDLE,UCHAR,UCHAR);
static FARPROC sym(const char *s) { return GetProcAddress(mod,s); }
static int check(ULONG rc,const char *s) { if(rc) { snprintf(err,sizeof(err),"%s: FT_STATUS=%lu",s,rc); return -1; } return 0; }
__declspec(dllexport) int ftdi_init(Context *c) {
 c->usb_ctx=0; c->usb_dev=0; c->read_timeout=1000; c->write_timeout=1000;
 if(!mod) mod=LoadLibraryW(L"E:\\Quartus_Prime_Lite_25.1\\quartus\\drivers\\usb-blaster\\x64\\usbblstr64.dll");
 if(!mod) { snprintf(err,sizeof(err),"LoadLibrary Altera driver failed: %lu",GetLastError()); return -1; } return 0;
}
__declspec(dllexport) void ftdi_deinit(Context *c) { (void)c; }
__declspec(dllexport) const char *ftdi_get_error_string(Context *c) { (void)c; return err; }
__declspec(dllexport) int ftdi_usb_open(Context *c,int vid,int pid) {
 if(vid!=0x09fb || pid!=0x6001) { snprintf(err,sizeof(err),"Bridge restricted to 09fb:6001"); return -1; }
 int rc=check(((FOPEN)sym("FT_Open"))(0,&c->usb_dev),"FT_Open");
 if(!rc) ((FT)sym("FT_SetTimeouts"))(c->usb_dev,c->read_timeout,c->write_timeout); return rc;
}
__declspec(dllexport) int ftdi_usb_open_desc(Context *c,int vid,int pid,const char *desc,const char *serial) { (void)desc;(void)serial; return ftdi_usb_open(c,vid,pid); }
__declspec(dllexport) int ftdi_usb_close(Context *c) { if(!c->usb_dev) return 0; int rc=check(((FH)sym("FT_Close"))(c->usb_dev),"FT_Close"); c->usb_dev=0; return rc; }
__declspec(dllexport) int ftdi_usb_reset(Context *c) { return check(((FH)sym("FT_ResetDevice"))(c->usb_dev),"FT_ResetDevice"); }
__declspec(dllexport) int ftdi_set_latency_timer(Context *c,UCHAR v) { return check(((FL)sym("FT_SetLatencyTimer"))(c->usb_dev,v),"FT_SetLatencyTimer"); }
__declspec(dllexport) int ftdi_get_latency_timer(Context *c,UCHAR *v) { return check(((FGL)sym("FT_GetLatencyTimer"))(c->usb_dev,v),"FT_GetLatencyTimer"); }
__declspec(dllexport) int ftdi_set_baudrate(Context *c,int v) { return check(((FD)sym("FT_SetBaudRate"))(c->usb_dev,v),"FT_SetBaudRate"); }
__declspec(dllexport) void ftdi_disable_bitbang(Context *c) { check(((FB)sym("FT_SetBitMode"))(c->usb_dev,0,0),"FT_SetBitMode"); }
__declspec(dllexport) int ftdi_tcioflush(Context *c) { return check(((FD)sym("FT_Purge"))(c->usb_dev,3),"FT_Purge"); }
__declspec(dllexport) int ftdi_write_data(Context *c,unsigned char *b,int n) { DWORD done=0; if(check(((FIO)sym("FT_Write"))(c->usb_dev,b,n,&done),"FT_Write")) return -1; return done; }
__declspec(dllexport) int ftdi_read_data(Context *c,unsigned char *b,int n) { DWORD done=0; ((FT)sym("FT_SetTimeouts"))(c->usb_dev,c->read_timeout,c->write_timeout); if(check(((FIO)sym("FT_Read"))(c->usb_dev,b,n,&done),"FT_Read")) return -1; return done; }
