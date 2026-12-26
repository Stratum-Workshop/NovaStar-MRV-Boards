// Temporary MDIO read only through MCU PB4=MDC / PB7=MDIO.
// Hard allowlist: GPIOB configuration/BOP, DBG_CTL0, DHCSR. No Flash/SRAM writes.
static bool net_ok=true;
static uint32_t net_read(uint32_t address){Result r=memory_word(address);if(!good(r))net_ok=false;return r.data;}
static bool net_write(uint32_t address,uint32_t value){
    if(address!=0xe000edf0 && address!=0xe0042004 && address!=0x48000400 && address!=0x48000404 && address!=0x4800040c && address!=0x48000418)return false;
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
