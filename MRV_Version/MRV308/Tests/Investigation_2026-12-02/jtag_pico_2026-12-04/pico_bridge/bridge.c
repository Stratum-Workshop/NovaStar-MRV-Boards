// RAM-only SWD/MDIO/SPI bridge. No IP processing in Pico.
// The e command temporarily writes GPIO/debug and PHY delay registers; Flash/SRAM are not written.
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
static bool keep_reset=false;
static bool halted_mdio=false;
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
    gpio_set_dir(10,GPIO_IN);gpio_set_dir(11,GPIO_IN);gpio_set_dir(6,(keep_reset&&!halted_mdio)?GPIO_OUT:GPIO_IN);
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
    if(keep_reset){puts("{\"error\":\"mcu_reset_held\"}");return;}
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
// Temporary MDIO read only through MCU PB4=MDC / PB7=MDIO.
// Hard allowlist: GPIOB configuration/BOP, DBG_CTL0, DHCSR. No Flash/SRAM writes.
static bool net_ok=true;
static uint32_t net_read(uint32_t address){Result r=memory_word(address);if(!good(r))net_ok=false;return r.data;}
static bool net_write(uint32_t address,uint32_t value){
    if(address!=0xe000edfc && address!=0x40021014 && address!=0xe000edf0 && address!=0xe0042004 && address!=0x48000400 && address!=0x48000404 && address!=0x4800040c && address!=0x48000418)return false;
    bool ok=dp_write(8,0)&&ap_write_setup(0,0x23000052)&&ap_write_setup(4,address)&&good(retry(true,false,12,value));
    Result fence=retry(false,true,12,0);ok=ok&&good(fence);if(!ok)net_ok=false;return ok;
}
static void mdio_levels(unsigned c,unsigned d){
    uint32_t set=(c?16:0)|(d?128:0),clear=(c?0:16)|(d?0:128);
    if(net_ok)net_write(0x48000418,set|(clear<<16));
}
static void mdio_out(unsigned bit){mdio_levels(0,bit);mdio_levels(1,bit);mdio_levels(0,bit);}
static unsigned mdio_in(void){mdio_levels(0,1);mdio_levels(1,1);unsigned v=(net_read(0x48000410)>>7)&1;mdio_levels(0,1);return v;}
static void mdio_bits(uint32_t value,unsigned n){for(unsigned i=n;i>0;i--)mdio_out((value>>(i-1))&1);}
static uint16_t mdio_read_reg(unsigned phy,unsigned reg,unsigned *ta){
    mdio_bits(0xffffffff,32);mdio_bits(1,2);mdio_bits(2,2);mdio_bits(phy,5);mdio_bits(reg,5);
    // The undriven TA slot is the release after REGAD. Clock/sample one ACK,
    // then 16 data bits, matching the Linux mdio-bitbang C22 read sequence.
    mdio_levels(0,1);unsigned ack=mdio_in();uint16_t value=0;
    for(unsigned i=0;i<16;i++)value=(value<<1)|mdio_in();
    mdio_in();mdio_in();*ta=ack;return value;
}
static void mdio_scan(void){
    if(!attached){puts("{\"error\":\"no_valid_dpidr\"}");return;}
    net_ok=true;
    uint32_t dh=net_read(0xe000edf0),vtor=net_read(0xe000ed08),dbg=net_read(0xe0042004);
    uint32_t mode=net_read(0x48000400),type=net_read(0x48000404),pud=net_read(0x4800040c),out=net_read(0x48000414);
    printf("{\"kind\":\"mdio_before\",\"dhcsr\":\"%08lx\",\"vtor\":\"%08lx\",\"dbg_ctl0\":\"%08lx\",\"mode\":\"%08lx\",\"type\":\"%08lx\",\"pud\":\"%08lx\",\"out\":\"%08lx\",\"mdio_pin\":7,\"mdc_pin\":4}\n",dh,vtor,dbg,mode,type,pud,out);
    if(!net_ok || (dh&0x20003) || vtor!=0x08000d00 || ((mode>>8)&3)!=1 || ((mode>>14)&3)!=0){puts("{\"error\":\"mdio_preconditions\"}");return;}
    // Manufacturer gd32f3x0_dbg.h: FWDGT_HOLD bit8 / WWDGT_HOLD bit9.
    net_write(0xe0042004,dbg|0x300);
    bool frozen=net_read(0xe0042004)==(dbg|0x300),halted=false,changed=false;
    uint32_t start=time_us_32();
    if(frozen && net_ok){
        net_write(0xe000edf0,0xa05f0003);
        for(unsigned i=0;i<50;i++){if(net_read(0xe000edf0)&0x20000){halted=true;break;}busy_wait_us_32(10);}
        if(halted && net_ok){
            // Only PB4/7 levels are touched; MDIO uses open drain (1 means released).
            mdio_levels(0,1);
            net_write(0x48000404,type|128);
            net_write(0x4800040c,(pud&~(3u<<14))|(1u<<14));
            net_write(0x48000400,(mode&~(3u<<14))|(1u<<14));changed=true;
            for(unsigned phy=0;phy<32 && net_ok;phy++){
                unsigned t2,t3;uint16_t id1=mdio_read_reg(phy,2,&t2),id2=mdio_read_reg(phy,3,&t3);
                bool present=!(t2&1)&&!(t3&1)&&id1!=0xffff&&id1!=0&&id2!=0xffff;
                printf("{\"kind\":\"phy_id\",\"phy\":%u,\"id1\":\"%04x\",\"id2\":\"%04x\",\"ta2\":%u,\"ta3\":%u,\"present\":%s}\n",phy,id1,id2,t2,t3,present?"true":"false");
                if(present){
                    static const unsigned regs[]={0,1,1,2,3,4,5,6,9,10,15,17,26,31};
                    for(unsigned j=0;j<sizeof(regs)/sizeof(regs[0]) && net_ok;j++){
                        unsigned t;unsigned val=mdio_read_reg(phy,regs[j],&t);
                        printf("{\"kind\":\"phy_reg\",\"phy\":%u,\"reg\":%u,\"value\":\"%04x\",\"ta\":%u}\n",phy,regs[j],val,t);
                    }
                }
            }
        }
    }
    bool transactions_ok=net_ok;
    // Cleanup is unconditional, even after a transfer failure. Reset fault sticky bits first.
    dp_write(0,0x1e);net_ok=true;
    if(changed){
        net_write(0x48000400,mode);net_write(0x48000404,type);net_write(0x4800040c,pud);
        uint32_t mask=0x90;net_write(0x48000418,(out&mask)|((~out&mask)<<16));
    }
    bool gpio_restored=net_read(0x48000400)==mode && net_read(0x48000404)==type && net_read(0x4800040c)==pud;
    net_write(0xe000edf0,0xa05f0000);
    bool running=!(net_read(0xe000edf0)&0x20003);
    net_write(0xe0042004,dbg);bool debug_restored=net_read(0xe0042004)==dbg;
    printf("{\"kind\":\"mdio_finished\",\"transactions_ok\":%s,\"watchdogs_frozen\":%s,\"halted_for_test\":%s,\"gpio_restored\":%s,\"core_running\":%s,\"debug_restored\":%s,\"cleanup_ok\":%s,\"elapsed_ms\":%lu}\n",transactions_ok?"true":"false",frozen?"true":"false",halted?"true":"false",gpio_restored?"true":"false",running?"true":"false",debug_restored?"true":"false",net_ok?"true":"false",(time_us_32()-start)/1000);
    release_all();
}

static bool prepared=false;
static void mdio_write_reg(unsigned phy,unsigned reg,uint16_t value){
    // Only the page selector and the two RGMII delay registers are used here.
    mdio_bits(0xffffffff,32);mdio_bits(1,2);mdio_bits(1,2);mdio_bits(phy,5);mdio_bits(reg,5);
    mdio_bits(2,2);mdio_bits(value,16);mdio_in();mdio_in();
}
static void prepare_ethernet(void){
    if(!attached||keep_reset){puts("{\"error\":\"attach_running_mcu_first\"}");return;}
    net_ok=true;
    uint32_t dh=net_read(0xe000edf0),vtor=net_read(0xe000ed08),dbg=net_read(0xe0042004);
    uint32_t mode=net_read(0x48000400),type=net_read(0x48000404),pud=net_read(0x4800040c),out=net_read(0x48000414);
    if(!net_ok||(dh&0x20003)||vtor!=0x08000d00||((mode>>8)&3)!=1||((mode>>14)&3)!=0){puts("{\"error\":\"prepare_preconditions\"}");return;}
    net_write(0xe0042004,dbg|0x300);bool frozen=net_read(0xe0042004)==(dbg|0x300);
    printf("{\"kind\":\"prepare_debug\",\"frozen\":%s,\"net_ok\":%s}\n",frozen?"true":"false",net_ok?"true":"false");
    bool halted=false,changed=false,success=false;
    uint16_t oldpage[2]={0},oldtx[2]={0},oldrx[2]={0};unsigned modified=0;
    if(frozen && net_ok){
        net_write(0xe000edf0,0xa05f0003);
        for(unsigned j=0;j<50;j++){if(net_read(0xe000edf0)&0x20000){halted=true;break;}busy_wait_us_32(10);}
        printf("{\"kind\":\"prepare_halt\",\"halted\":%s,\"dhcsr\":\"%08lx\",\"net_ok\":%s}\n",halted?"true":"false",net_read(0xe000edf0),net_ok?"true":"false");
        if(halted && net_ok){
            mdio_levels(0,1);net_write(0x48000404,type|128);
            net_write(0x4800040c,(pud&~(3u<<14))|(1u<<14));
            net_write(0x48000400,(mode&~(3u<<14))|(1u<<14));changed=true;success=true;
            for(unsigned k=0;k<2 && net_ok;k++){
                unsigned phy=k+2,ta;
                uint16_t id1=mdio_read_reg(phy,2,&ta);printf("{\"kind\":\"prepare_id\",\"phy\":%u,\"id1\":\"%04x\",\"ta\":%u,\"net_ok\":%s}\n",phy,id1,ta,net_ok?"true":"false");if(ta||id1!=0x1c){success=false;break;}
                uint16_t id2=mdio_read_reg(phy,3,&ta);if(ta||id2!=0xc916){success=false;break;}
                oldpage[k]=mdio_read_reg(phy,31,&ta);if(ta){success=false;break;}
                mdio_write_reg(phy,31,0xa43);
                uint16_t clock_ctl=mdio_read_reg(phy,0x19,&ta);
                printf("{\"kind\":\"phy_clock\",\"phy\":%u,\"ctl\":\"%04x\",\"clkout_25mhz\":%s}\n",phy,clock_ctl,((clock_ctl&0x801)==1&&!ta)?"true":"false");
                if(ta||(clock_ctl&0x801)!=1){success=false;mdio_write_reg(phy,31,oldpage[k]);break;}
                mdio_write_reg(phy,31,0xd08);
                oldtx[k]=mdio_read_reg(phy,0x11,&ta);if(ta){success=false;mdio_write_reg(phy,31,oldpage[k]);break;}
                oldrx[k]=mdio_read_reg(phy,0x15,&ta);if(ta){success=false;mdio_write_reg(phy,31,oldpage[k]);break;}
                modified=k+1;
                mdio_write_reg(phy,0x11,oldtx[k]|0x100);
                mdio_write_reg(phy,0x15,oldrx[k]|8);
                uint16_t tx=mdio_read_reg(phy,0x11,&ta);success=success&&!ta&&tx==(oldtx[k]|0x100);
                uint16_t rx=mdio_read_reg(phy,0x15,&ta);success=success&&!ta&&rx==(oldrx[k]|8);
                mdio_write_reg(phy,31,oldpage[k]);
                printf("{\"kind\":\"phy_delay\",\"phy\":%u,\"page_before\":\"%04x\",\"tx_before\":\"%04x\",\"rx_before\":\"%04x\",\"tx_after\":\"%04x\",\"rx_after\":\"%04x\"}\n",phy,oldpage[k],oldtx[k],oldrx[k],tx,rx);
            }
            success=success&&net_ok;
            if(!success){
                dp_write(0,0x1e);net_ok=true;
                for(unsigned k=0;k<modified;k++){
                    mdio_write_reg(k+2,31,0xd08);mdio_write_reg(k+2,0x11,oldtx[k]);mdio_write_reg(k+2,0x15,oldrx[k]);mdio_write_reg(k+2,31,oldpage[k]);
                }
            }
        }
    }
    dp_write(0,0x1e);net_ok=true;
    if(changed){net_write(0x48000400,mode);net_write(0x48000404,type);net_write(0x4800040c,pud);net_write(0x48000418,(out&0x90)|((~out&0x90)<<16));}
    success=success&&net_read(0x48000400)==mode&&net_read(0x48000404)==type&&net_read(0x4800040c)==pud;
    net_write(0xe000edf0,0xa05f0000);net_write(0xe0042004,dbg);
    success=success&&net_read(0xe0042004)==dbg&&net_ok;
    if(success){
        keep_reset=true;nrst(true);sleep_ms(2);
        uint32_t amode=net_read(0x48000000);
        bool reset_verified=net_ok&&(amode&((3u<<10)|(3u<<14)|(3u<<30)))==0;
        if(reset_verified){
            gpio_put(5,1);gpio_set_dir(5,GPIO_OUT);
            gpio_put(1,0);gpio_set_dir(1,GPIO_OUT);gpio_put(3,0);gpio_set_dir(3,GPIO_OUT);
            gpio_set_dir(7,GPIO_IN);gpio_disable_pulls(7);prepared=true;
        }else{keep_reset=false;nrst(false);success=false;}
        printf("{\"kind\":\"prepared\",\"success\":%s,\"mcu_reset_held\":%s,\"gpioa_mode_under_reset\":\"%08lx\",\"flash_written\":false}\n",success?"true":"false",keep_reset?"true":"false",amode);
    }else puts("{\"error\":\"phy_prepare_failed_restored_mcu\"}");
    release_all();
}
static unsigned spi_byte(unsigned value){
    unsigned in=0;
    for(unsigned i=0;i<8;i++){
        gpio_put(1,0);gpio_put(3,(value>>(7-i))&1);busy_wait_us_32(1);
        gpio_put(1,1);busy_wait_us_32(1);in=(in<<1)|gpio_get(7);gpio_put(1,0);
    }
    return in;
}
static void fpga_status(void){
    if(!prepared||!keep_reset){puts("{\"error\":\"not_prepared\"}");return;}
    gpio_put(1,0);sleep_ms(2);spi_byte(0xa5);
    uint8_t bytes[96];for(unsigned i=0;i<96;i++)bytes[i]=spi_byte(0);
    printf("{\"kind\":\"fpga_status\",\"nrst\":%u,\"hex\":\"",gpio_get(6));
    for(unsigned i=0;i<96;i++)printf("%02x",bytes[i]);puts("\"}");
}
static void restore_stock(void){
    gpio_set_dir(1,GPIO_IN);gpio_set_dir(3,GPIO_IN);gpio_set_dir(5,GPIO_IN);
    keep_reset=false;prepared=false;release_all();puts("{\"kind\":\"released_stock_mcu\"}");
}

static bool attach_held(void){
 configure(10,11,1000,1,0,1);select_swd(1);
 Result id=retry(false,true,0,0);
 attached=good(id)&&id.data==0x2ba01477;
 if(!attached)return false;
 attach();net_ok=true;return true;
}
static void halt_for_mdio(void){
 if(halted_mdio){puts("{\"error\":\"already_halted\"}");return;}
 // Release SPI before lifting MCU reset, and catch reset before its first instruction.
 gpio_set_dir(1,GPIO_IN);gpio_set_dir(3,GPIO_IN);gpio_set_dir(5,GPIO_IN);
 keep_reset=true;nrst(true);sleep_ms(2);
 bool ok=attach_held();
 if(ok){net_write(0xe000edfc,1);net_write(0xe000edf0,0xa05f0003);ok=net_ok;}
 if(ok){
  nrst(false);bool halted=false;
  for(unsigned i=0;i<100;i++){if(net_read(0xe000edf0)&0x20000){halted=true;break;}sleep_ms(1);}
  ok=halted&&net_ok;
 }
 uint32_t mode=net_read(0x48000000);
 ok=ok&&(mode&((3u<<10)|(3u<<14)|(3u<<30)))==0;
 if(ok){
  uint32_t ahb=net_read(0x40021014);net_write(0x40021014,ahb|0x60000);
  net_write(0xe0042004,0x300);
  uint32_t bm=net_read(0x48000400),bt=net_read(0x48000404);
  mdio_levels(0,1);net_write(0x48000404,(bt&~16u)|128);
  net_write(0x48000400,(bm&~((3u<<8)|(3u<<14)))|(1u<<8)|(1u<<14));
  ok=net_ok&&(net_read(0xe000edf0)&0x20000);
 }
 halted_mdio=ok;
 if(!ok)nrst(true);
 if(ok){
  gpio_put(5,1);gpio_set_dir(5,GPIO_OUT);
  gpio_put(1,0);gpio_set_dir(1,GPIO_OUT);gpio_put(3,0);gpio_set_dir(3,GPIO_OUT);
  gpio_set_dir(7,GPIO_IN);gpio_disable_pulls(7);prepared=true;
 }
 printf("{\"kind\":\"mdio_halted\",\"success\":%s,\"nrst\":%u,\"gpioa_mode\":\"%08lx\",\"flash_written\":false}\n",ok?"true":"false",gpio_get(6),mode);
 release_all();
}
static void phy_access(unsigned phy,unsigned page,unsigned reg,bool write,unsigned value){
 if(!halted_mdio||!prepared||!keep_reset||(phy!=2&&phy!=3)||page>65535||reg>30){puts("{\"error\":\"phy_arguments_or_state\"}");return;}
 if(write&&!((page==0&&reg==0)||(page==0xd08&&(reg==0x11||reg==0x15))||(page==0xa43&&reg==0x19))){puts("{\"error\":\"phy_write_allowlist\"}");return;}
 if(!attach_held()){puts("{\"error\":\"swd_attach\"}");return;}
 if(!(net_read(0xe000edf0)&0x20000)){nrst(true);halted_mdio=false;puts("{\"error\":\"mcu_no_longer_halted_reset_asserted\"}");release_all();return;}
 unsigned ta;uint16_t oldpage=mdio_read_reg(phy,31,&ta);bool ok=!ta&&net_ok;
 mdio_write_reg(phy,31,page);uint16_t before=mdio_read_reg(phy,reg,&ta);ok=ok&&!ta&&net_ok;
 if(write&&ok)mdio_write_reg(phy,reg,value);
 uint16_t after=mdio_read_reg(phy,reg,&ta);ok=ok&&!ta&&net_ok;
 mdio_write_reg(phy,31,oldpage);
 printf("{\"kind\":\"phy_access\",\"phy\":%u,\"page\":\"%04x\",\"reg\":%u,\"write\":%s,\"before\":\"%04x\",\"after\":\"%04x\",\"success\":%s}\n",phy,page,reg,write?"true":"false",before,after,ok&&net_ok?"true":"false");
 release_all();
}
static void fpga_capture(bool tx){
 if(!prepared||!keep_reset){puts("{\"error\":\"not_prepared\"}");return;}
 gpio_put(1,0);sleep_ms(2);
 if(!tx){spi_byte(0xa8);sleep_ms(2);}
 spi_byte(tx?0xa7:0xa6);
 uint8_t bytes[528];for(unsigned i=0;i<528;i++)bytes[i]=spi_byte(0);
 printf("{\"kind\":\"fpga_capture\",\"tx\":%s,\"hex\":\"",tx?"true":"false");
 for(unsigned i=0;i<528;i++)printf("%02x",bytes[i]);puts("\"}");
 if(!tx){sleep_ms(2);spi_byte(0xa9);}
}
static void diagnostic_restore(void){
 halted_mdio=false;keep_reset=true;
 nrst(true);gpio_set_dir(1,GPIO_IN);gpio_set_dir(3,GPIO_IN);gpio_set_dir(5,GPIO_IN);
 if(attach_held()){
  net_write(0xe000edfc,0);net_write(0xe000edf0,0xa05f0000);net_write(0xe0042004,0);
 }
 halted_mdio=false;restore_stock();
}

// Dedicated FPGA JTAG. Existing SWD/SPI/NRST commands remain separate.
// Text transport returns one JSON line per command; scans are LSB first.
#define JTDO 18u
#define JTCK 19u
#define JTMS 20u
#define JTDI 21u
enum {JT_RESET,JT_IDLE,JT_DRSELECT,JT_DRCAPTURE,JT_DRSHIFT,JT_DREXIT1,
      JT_DRPAUSE,JT_DREXIT2,JT_DRUPDATE,JT_IRSELECT,JT_IRCAPTURE,JT_IRSHIFT,
      JT_IREXIT1,JT_IRPAUSE,JT_IREXIT2,JT_IRUPDATE};
static const uint8_t jt_next[16][2]={
 {JT_IDLE,JT_RESET},{JT_IDLE,JT_DRSELECT},{JT_DRCAPTURE,JT_IRSELECT},
 {JT_DRSHIFT,JT_DREXIT1},{JT_DRSHIFT,JT_DREXIT1},{JT_DRPAUSE,JT_DRUPDATE},
 {JT_DRPAUSE,JT_DREXIT2},{JT_DRSHIFT,JT_DRUPDATE},{JT_IDLE,JT_DRSELECT},
 {JT_IRCAPTURE,JT_RESET},{JT_IRSHIFT,JT_IREXIT1},{JT_IRSHIFT,JT_IREXIT1},
 {JT_IRPAUSE,JT_IRUPDATE},{JT_IRPAUSE,JT_IREXIT2},{JT_IRSHIFT,JT_IRUPDATE},
 {JT_IDLE,JT_DRSELECT}};
static const char *jt_names[16]={"RESET","IDLE","DRSELECT","DRCAPTURE","DRSHIFT",
 "DREXIT1","DRPAUSE","DREXIT2","DRUPDATE","IRSELECT","IRCAPTURE","IRSHIFT",
 "IREXIT1","IRPAUSE","IREXIT2","IRUPDATE"};
static bool jt_enabled=false;
static unsigned jt_state=JT_RESET,jt_khz=100;
static uint32_t jt_half_cycles=625;
static uint64_t jt_edges=0;
static uint8_t jt_in[512],jt_out[512];
static char jt_hex[1025];
static unsigned jt_tick(unsigned tms,unsigned tdi){
 gpio_put(JTCK,0);gpio_put(JTMS,tms);gpio_put(JTDI,tdi);
 busy_wait_at_least_cycles(jt_half_cycles);
 gpio_put(JTCK,1);busy_wait_at_least_cycles(jt_half_cycles);
 unsigned value=gpio_get(JTDO);
 gpio_put(JTCK,0);
 jt_state=jt_next[jt_state][!!tms];jt_edges++;return value;
}
static void jt_enable(void){
 if(jt_enabled)return;
 uint32_t mask=(1u<<JTDO)|(1u<<JTCK)|(1u<<JTMS)|(1u<<JTDI);
 gpio_init_mask(mask);gpio_set_dir_in_masked(mask);
 for(unsigned p=JTDO;p<=JTDI;p++){
  gpio_disable_pulls(p);gpio_set_drive_strength(p,GPIO_DRIVE_STRENGTH_2MA);
  gpio_set_slew_rate(p,GPIO_SLEW_RATE_SLOW);
 }
 gpio_put(JTCK,0);gpio_put(JTMS,1);gpio_put(JTDI,0);
 gpio_set_dir_out_masked(mask&~(1u<<JTDO));
 jt_enabled=true;
 for(unsigned i=0;i<8;i++)jt_tick(1,0);
 jt_state=JT_RESET;
}
static void jt_release(void){
 gpio_set_dir_in_masked((1u<<JTDO)|(1u<<JTCK)|(1u<<JTMS)|(1u<<JTDI));
 jt_enabled=false;
}
static bool jt_move(unsigned goal){
 jt_enable();
 if(goal==JT_RESET){for(unsigned i=0;i<8;i++)jt_tick(1,0);return true;}
 unsigned queue[16],rd=0,wr=0;int prev[16],via[16];
 for(unsigned i=0;i<16;i++)prev[i]=-1;
 queue[wr++]=jt_state;prev[jt_state]=(int)jt_state;
 while(rd<wr && prev[goal]<0){unsigned s=queue[rd++];
  for(unsigned bit=0;bit<2;bit++){unsigned n=jt_next[s][bit];
   if(prev[n]<0){prev[n]=(int)s;via[n]=(int)bit;queue[wr++]=n;}
  }
 }
 unsigned path[16],count=0,pos=goal;
 while(pos!=jt_state){if(prev[pos]<0 || count>=16)return false;
  path[count++]=(unsigned)via[pos];pos=(unsigned)prev[pos];}
 while(count)jt_tick(path[--count],0);
 return true;
}
static int jt_nibble(char c){
 if(c>='0'&&c<='9')return c-'0';
 if(c>='a'&&c<='f')return c-'a'+10;
 if(c>='A'&&c<='F')return c-'A'+10;
 return -1;
}
static void jt_command(const char *command){
 while(*command==' '||*command=='\t')command++;
 char op=0,arg[32]={0};unsigned count=0;unsigned long us=0;
 if(sscanf(command," %c",&op)!=1){puts("{\"error\":\"jtag_command\"}");return;}
 if(op=='P'){
  uint32_t levels=gpio_get_all();
  printf("{\"kind\":\"jtag_pins\",\"enabled\":%s,\"tdo\":%u,\"tck\":%u,\"tms\":%u,\"tdi\":%u}\n",
   jt_enabled?"true":"false",(levels>>JTDO)&1,(levels>>JTCK)&1,(levels>>JTMS)&1,(levels>>JTDI)&1);return;
 }
 if(op=='X'){jt_release();puts("{\"kind\":\"jtag_released\"}");return;}
 if(op=='F'){
  if(sscanf(command+1,"%u",&count)!=1 || count<1 || count>1000){puts("{\"error\":\"jtag_frequency\"}");return;}
  jt_khz=count;jt_half_cycles=(clock_get_hz(clk_sys)+2u*count*1000u-1)/(2u*count*1000u);
  printf("{\"kind\":\"jtag_frequency\",\"requested_khz\":%u,\"half_cycles\":%lu,\"clk_sys_hz\":%lu}\n",jt_khz,jt_half_cycles,clock_get_hz(clk_sys));return;
 }
 if(op=='S'){
  if(sscanf(command+1,"%31s",arg)!=1){puts("{\"error\":\"jtag_state\"}");return;}
  unsigned goal=16;for(unsigned i=0;i<16;i++)if(!strcmp(arg,jt_names[i]))goal=i;
  if(goal==16 || !jt_move(goal)){puts("{\"error\":\"jtag_state\"}");return;}
  printf("{\"kind\":\"jtag_state\",\"state\":\"%s\"}\n",jt_names[jt_state]);return;
 }
 if(op=='R'){
  if(sscanf(command+1,"%u %lu",&count,&us)<1 || count>2000000u || us>10000000u){puts("{\"error\":\"jtag_runtest\"}");return;}
  jt_move(JT_IDLE);uint64_t start=time_us_64();
  for(unsigned i=0;i<count;i++)jt_tick(0,0);
  uint64_t elapsed=time_us_64()-start;
  if(elapsed<us)busy_wait_us_32((uint32_t)(us-elapsed));
  printf("{\"kind\":\"jtag_runtest\",\"cycles\":%u,\"elapsed_us\":%llu}\n",count,time_us_64()-start);return;
 }
 if(op=='I'||op=='D'){
  int offset=0;
  if(sscanf(command+1,"%u %n",&count,&offset)!=1 || count<1 || count>4096){puts("{\"error\":\"jtag_scan_bits\"}");return;}
  const char *hex=command+1+offset;size_t digits=strlen(hex);
  if(!digits || digits>(count+3u)/4u){puts("{\"error\":\"jtag_scan_hex_length\"}");return;}
  memset(jt_in,0,sizeof(jt_in));memset(jt_out,0,sizeof(jt_out));
  for(unsigned i=0;i<digits;i++){
   int nibble=jt_nibble(hex[digits-1-i]);
   if(nibble<0){puts("{\"error\":\"jtag_scan_hex\"}");return;}
   jt_in[i/2]|=(uint8_t)(nibble<<(4*(i&1)));
  }
  if((count&7) && (jt_in[(count-1)/8]>>(count&7))){puts("{\"error\":\"jtag_scan_high_bits\"}");return;}
  jt_move(op=='I'?JT_IRSHIFT:JT_DRSHIFT);
  for(unsigned i=0;i<count;i++){
   unsigned value=jt_tick(i==count-1,(jt_in[i/8]>>(i&7))&1);
   jt_out[i/8]|=(uint8_t)(value<<(i&7));
  }
  jt_move(JT_IDLE);
  unsigned ndigits=(count+3u)/4u;
  for(unsigned i=0;i<ndigits;i++)jt_hex[ndigits-1-i]="0123456789abcdef"[(jt_out[i/2]>>(4*(i&1)))&15];
  jt_hex[ndigits]=0;
  printf("{\"kind\":\"jtag_scan\",\"ir\":%s,\"bits\":%u,\"tdo\":\"%s\",\"state\":\"%s\"}\n",op=='I'?"true":"false",count,jt_hex,jt_names[jt_state]);return;
 }
 puts("{\"error\":\"jtag_unknown_command\"}");
}

int main(void){
    uint32_t mask=0x3ffu|(1u<<10)|(1u<<11)|(15u<<18)|(1u<<28);
    gpio_init_mask(mask);gpio_set_dir_in_masked(mask);for(unsigned i=0;i<30;i++)if(mask&(1u<<i))gpio_disable_pulls(i);
    stdio_init_all();stdio_set_translate_crlf(&stdio_usb,false);release_all();
    char command[1400];unsigned n=0;
    while(true){
        int c=getchar_timeout_us(1000);if(c<0)continue;
        if(c=='\r'||c=='\n'){
            command[n]=0;
            if(command[0]=='?')puts("{\"kind\":\"swd_probe\",\"version\":\"bridge-6.0\",\"storage\":\"RAM\",\"pins\":[10,11],\"jtag_pins\":{\"tdo\":18,\"tck\":19,\"tms\":20,\"tdi\":21},\"jtag_max_bits\":4096,\"nrst_gpio\":6,\"target_memory_write_supported\":false}");
            else if(command[0]=='J')jt_command(command+1);
            else if(command[0]=='s')status();
            else if(command[0]=='e')prepare_ethernet();
            else if(command[0]=='r')fpga_status();
            else if(command[0]=='z')diagnostic_restore();
            else if(command[0]=='h')halt_for_mdio();
            else if(command[0]=='n')mdio_scan();
            else if(command[0]=='c')fpga_capture(command[1]=='t');
            else if(command[0]=='j'){unsigned ph,pg,rg,val;int n=sscanf(command+1,"%u %x %x %x",&ph,&pg,&rg,&val);if(n>=3)phy_access(ph,pg,rg,n==4,n==4?val:0);else puts("{\"error\":\"phy_arguments\"}");}
            else if(command[0]=='p'){unsigned d,c,k,m,r,t,ph,pu;if(sscanf(command+1,"%u %u %u %u %u %u %u %u",&d,&c,&k,&m,&r,&t,&ph,&pu)==8)probe(d,c,k,m,r,t,ph,pu);else puts("{\"error\":\"probe_arguments\"}");}
            else if(command[0]=='i')attach();
            else if(command[0]=='d'){unsigned addr;if(sscanf(command+1,"%x",&addr)==1)result_json("dp_read",retry(false,true,addr&12,0));}
            else if(command[0]=='m'){unsigned long addr;unsigned count;if(sscanf(command+1,"%lx %u",&addr,&count)==2)memory(addr,count);}
            else if(command[0]=='x'){release_all();puts("{\"kind\":\"released\",\"gpio_oe\":0}");}
            n=0;
        }else if(n<sizeof(command)-1)command[n++]=(char)c;
    }
}
