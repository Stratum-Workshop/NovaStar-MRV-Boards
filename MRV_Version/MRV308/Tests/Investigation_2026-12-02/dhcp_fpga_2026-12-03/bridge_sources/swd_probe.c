// RAM-only direct SWD for GD32. Never writes target memory, Flash or option bytes.
// SWD framing/timing reference: ARM CMSIS-DAP SW_DP.c; protocol selection: Arm pyOCD swj.py.
// GP0-9/28 remain inputs, except GP6 may briefly assert NRST open-drain (low or Hi-Z).
// GP10/11 are exchanged in software. All pins return to input between probe commands.
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <inttypes.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "hardware/gpio.h"
#include "hardware/clocks.h"
static unsigned dio=10,clk=11,khz=100,turn=1,phase=0,pull=1;
static uint32_t delay_cycles=625;
static bool attached=false;
typedef struct {uint32_t data;unsigned ack,parity_bit,parity_ok;} Result;
static inline void delay_half(void){busy_wait_at_least_cycles(delay_cycles);}
static inline void clock_cycle(void){gpio_put(clk,0);delay_half();gpio_put(clk,1);delay_half();}
static inline void write_bit(unsigned b){gpio_put(dio,b&1);clock_cycle();}
static inline unsigned read_bit(void){
    gpio_put(clk,0);delay_half();unsigned v;
    if(phase==0){v=gpio_get(dio);gpio_put(clk,1);delay_half();}
    else {gpio_put(clk,1);delay_half();v=gpio_get(dio);}
    return v;
}
static void bits(uint32_t value,unsigned n){for(unsigned i=0;i<n;i++)write_bit(value>>i);}
static void direction_in(void){gpio_set_dir(dio,GPIO_IN);}
static void direction_out(void){gpio_set_dir(dio,GPIO_OUT);}
static void release_all(void){
    gpio_set_dir(10,GPIO_IN);gpio_set_dir(11,GPIO_IN);gpio_set_dir(6,GPIO_IN);
    gpio_disable_pulls(10);gpio_disable_pulls(11);gpio_disable_pulls(6);
    attached=false;
}
static void nrst(bool low){gpio_put(6,0);gpio_set_dir(6,low?GPIO_OUT:GPIO_IN);}
static void configure(unsigned d,unsigned c,unsigned speed,unsigned t,unsigned ph,unsigned pu){
    release_all();dio=d;clk=c;khz=speed;turn=t;phase=ph;pull=pu;
    delay_cycles=clock_get_hz(clk_sys)/(2u*speed*1000u);if(delay_cycles<1)delay_cycles=1;
    gpio_set_drive_strength(dio,GPIO_DRIVE_STRENGTH_2MA);gpio_set_drive_strength(clk,GPIO_DRIVE_STRENGTH_2MA);
    gpio_set_slew_rate(dio,GPIO_SLEW_RATE_SLOW);gpio_set_slew_rate(clk,GPIO_SLEW_RATE_SLOW);
    gpio_set_pulls(dio,pu==1,pu==2);gpio_disable_pulls(clk);
    gpio_put(dio,1);gpio_put(clk,1);gpio_set_dir(clk,GPIO_OUT);direction_out();
}
static void reset_line(void){direction_out();bits(0xffffffff,32);bits(0xffffffff,32);}
static void select_swd(unsigned method){
    reset_line();
    if(method==1){bits(0xe79e,16);reset_line();}
    else if(method==2){
        // JTAG to dormant, then 128-bit selection alert and SWD activation.
        bits(0x33bbbbba,32);bits(0,7);bits(0xff,8);
        bits(0x6209f392,32);bits(0x86852d95,32);bits(0xe3ddafe9,32);bits(0x19bc0ea2,32);
        bits(0x01a0,12);reset_line();
    }else if(method==3){bits(0xedb6,16);reset_line();}
    bits(0,8);
}
static Result transfer(bool ap,bool read,unsigned address,uint32_t value){
    Result r={0,0,0,0};
    unsigned a2=(address>>2)&1,a3=(address>>3)&1;
    unsigned parity=(ap?1:0)^(read?1:0)^a2^a3;
    unsigned req=1|((ap?1:0)<<1)|((read?1:0)<<2)|(a2<<3)|(a3<<4)|(parity<<5)|0x80;
    direction_out();bits(req,8);direction_in();for(unsigned i=0;i<turn;i++)clock_cycle();
    for(unsigned i=0;i<3;i++)r.ack|=read_bit()<<i;
    if(r.ack==1 && read){
        unsigned p=0;
        for(unsigned i=0;i<32;i++){unsigned b=read_bit();r.data|=(uint32_t)b<<i;p^=b;}
        r.parity_bit=read_bit();r.parity_ok=(p==r.parity_bit);
        for(unsigned i=0;i<turn;i++)clock_cycle();direction_out();
    }else if(r.ack==1){
        for(unsigned i=0;i<turn;i++)clock_cycle();direction_out();bits(value,32);
        bits(__builtin_parity(value),1);r.parity_ok=1;r.data=value;
    }else{
        for(unsigned i=0;i<turn;i++)clock_cycle();direction_out();
    }
    bits(0,8);return r;
}
static Result retry(bool ap,bool read,unsigned address,uint32_t value){
    Result r={0,0,0,0};
    for(unsigned i=0;i<32;i++){r=transfer(ap,read,address,value);if(r.ack!=2)break;busy_wait_us_32(10);}
    return r;
}
static bool good(Result r){return r.ack==1 && r.parity_ok;}
// Only these DP/AP setup writes exist. There is deliberately no memory-write command.
static bool dp_write(unsigned address,uint32_t value){
    if(address!=0 && address!=4 && address!=8)return false;
    return good(retry(false,false,address,value));
}
static bool ap_write_setup(unsigned address,uint32_t value){
    if(address!=0 && address!=4)return false;
    return good(retry(true,false,address,value));
}
static Result ap_read(unsigned reg){
    Result r={0,0,0,0};if(!dp_write(8,reg&0xf0))return r;
    r=retry(true,true,reg&0xc,0);if(!good(r))return r;
    return retry(false,true,12,0);
}
static Result memory_word(uint32_t address){
    Result r={0,0,0,0};
    if(!dp_write(8,0) || !ap_write_setup(0,0x23000052) || !ap_write_setup(4,address))return r;
    r=retry(true,true,12,0);if(!good(r))return r;
    return retry(false,true,12,0);
}
static void result_json(const char *kind,Result r){
    printf("{\"kind\":\"%s\",\"ack\":%u,\"data\":\"%08lx\",\"parity_bit\":%u,\"parity_ok\":%u}\n",kind,r.ack,r.data,r.parity_bit,r.parity_ok);
}
static void status(void){
    release_all();
    for(unsigned pu=0;pu<3;pu++){
        gpio_set_pulls(10,pu==1,pu==2);gpio_set_pulls(11,pu==1,pu==2);sleep_ms(2);
        unsigned high10=0,high11=0,edges10=0,edges11=0;uint32_t prev=gpio_get_all();
        for(unsigned i=0;i<2000;i++){uint32_t now=gpio_get_all();high10+=(now>>10)&1;high11+=(now>>11)&1;edges10+=((now^prev)>>10)&1;edges11+=((now^prev)>>11)&1;prev=now;busy_wait_us_32(1);}
        printf("{\"kind\":\"passive\",\"pull\":%u,\"samples\":2000,\"high10\":%u,\"high11\":%u,\"edges10\":%u,\"edges11\":%u,\"nrst\":%u,\"all_levels\":%lu}\n",pu,high10,high11,edges10,edges11,gpio_get(6),gpio_get_all());
    }
    release_all();
}
static void probe(unsigned d,unsigned c,unsigned speed,unsigned method,unsigned reset,unsigned t,unsigned ph,unsigned pu){
    if(!((d==10&&c==11)||(d==11&&c==10))||speed<1||speed>2000||method>3||reset>3||t<1||t>4||ph>1||pu>2){puts("{\"error\":\"arguments\"}");return;}
    configure(d,c,speed,t,ph,pu);
    unsigned before=gpio_get(6);
    if(reset){nrst(true);sleep_ms(5);}
    unsigned low=gpio_get(6);
    if(reset==2){nrst(false);busy_wait_us_32(10);}
    uint32_t start=time_us_32();select_swd(method);
    if(reset==3){nrst(false);busy_wait_us_32(1);}
    Result r[3];for(unsigned i=0;i<3;i++)r[i]=retry(false,true,0,0);
    bool stable=good(r[0])&&good(r[1])&&good(r[2])&&r[0].data==r[1].data&&r[0].data==r[2].data&&(r[0].data&0xfff)==0x477;
    nrst(false);
    printf("{\"kind\":\"probe\",\"dio\":%u,\"clk\":%u,\"khz_nominal\":%u,\"method\":%u,\"reset_mode\":%u,\"turnaround\":%u,\"phase\":%u,\"pull\":%u,\"nrst_before\":%u,\"nrst_during\":%u,\"elapsed_us\":%lu,\"stable_arm_dpidr\":%s,\"ack\":[%u,%u,%u],\"data\":[\"%08lx\",\"%08lx\",\"%08lx\"],\"parity_ok\":[%u,%u,%u]}\n",d,c,speed,method,reset,t,ph,pu,before,low,time_us_32()-start,stable?"true":"false",r[0].ack,r[1].ack,r[2].ack,r[0].data,r[1].data,r[2].data,r[0].parity_ok,r[1].parity_ok,r[2].parity_ok);
    if(stable){attached=true;}else release_all();
}
static void attach(void){
    if(!attached){puts("{\"error\":\"no_valid_dpidr\"}");return;}
    bool ok=dp_write(0,0x1e)&&dp_write(8,0)&&dp_write(4,0x50000000);
    Result control={0,0,0,0};
    for(unsigned i=0;i<100;i++){control=retry(false,true,4,0);if(good(control)&&(control.data&0xa0000000)==0xa0000000)break;busy_wait_us_32(100);}
    printf("{\"kind\":\"attach\",\"setup_writes_ok\":%s,\"ctrlstat\":\"%08lx\",\"ack\":%u,\"parity_ok\":%u}\n",ok?"true":"false",control.data,control.ack,control.parity_ok);
    result_json("apidr",ap_read(0xfc));
}
static void memory(uint32_t address,unsigned count){
    if(!attached||count<1||count>256||(address&3)){puts("{\"error\":\"memory_arguments\"}");return;}
    printf("{\"kind\":\"memory\",\"address\":\"%08lx\",\"words\":[",address);
    unsigned completed=0;Result r={0,0,0,0};
    for(unsigned i=0;i<count;i++){
        r=memory_word(address+i*4);if(!good(r))break;
        printf("%s\"%08lx\"",completed?",":"",r.data);completed++;
    }
    printf("],\"completed\":%u,\"ack\":%u,\"parity_ok\":%u}\n",completed,r.ack,r.parity_ok);
}
int main(void){
    uint32_t mask=0x3ffu|(1u<<10)|(1u<<11)|(1u<<28);
    gpio_init_mask(mask);gpio_set_dir_in_masked(mask);for(unsigned i=0;i<30;i++)if(mask&(1u<<i))gpio_disable_pulls(i);
    stdio_init_all();stdio_set_translate_crlf(&stdio_usb,false);release_all();
    char command[120];unsigned n=0;
    while(true){
        int c=getchar_timeout_us(1000);if(c<0)continue;
        if(c=='\r'||c=='\n'){
            command[n]=0;
            if(command[0]=='?')puts("{\"kind\":\"swd_probe\",\"version\":\"1.0\",\"storage\":\"RAM\",\"pins\":[10,11],\"nrst_gpio\":6,\"target_memory_write_supported\":false}");
            else if(command[0]=='s')status();
            else if(command[0]=='p'){unsigned d,c,k,m,r,t,ph,pu;if(sscanf(command+1,"%u %u %u %u %u %u %u %u",&d,&c,&k,&m,&r,&t,&ph,&pu)==8)probe(d,c,k,m,r,t,ph,pu);else puts("{\"error\":\"probe_arguments\"}");}
            else if(command[0]=='i')attach();
            else if(command[0]=='d'){unsigned addr;if(sscanf(command+1,"%x",&addr)==1)result_json("dp_read",retry(false,true,addr&12,0));}
            else if(command[0]=='m'){unsigned long addr;unsigned count;if(sscanf(command+1,"%lx %u",&addr,&count)==2)memory(addr,count);}
            else if(command[0]=='x'){release_all();puts("{\"kind\":\"released\",\"gpio_oe\":0}");}
            n=0;
        }else if(n<sizeof(command)-1)command[n++]=(char)c;
    }
}
