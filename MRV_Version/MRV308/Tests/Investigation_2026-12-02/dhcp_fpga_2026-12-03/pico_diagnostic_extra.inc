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
