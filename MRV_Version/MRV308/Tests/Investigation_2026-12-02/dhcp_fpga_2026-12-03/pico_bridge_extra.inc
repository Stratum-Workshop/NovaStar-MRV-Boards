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
