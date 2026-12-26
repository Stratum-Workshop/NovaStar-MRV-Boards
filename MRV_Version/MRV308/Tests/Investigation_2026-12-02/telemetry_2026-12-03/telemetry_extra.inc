#include "hardware/adc.h"
static void telemetry_regs(void){
 if(!halted_mdio||!attach_held()){puts("{\"error\":\"need_halted_mcu\"}");return;}
 const uint32_t a[]={0xe000ed00,0xe000edf0,0xe000ed08,0x40021000,0x40021004,0x40021014,0x40021018,0x40021030,0x48000000,0x48000400};
 for(unsigned i=0;i<sizeof(a)/sizeof(a[0]);i++)printf("{\"kind\":\"telemetry_register\",\"address\":\"%08lx\",\"value\":\"%08lx\"}\n",a[i],net_read(a[i]));
 printf("{\"kind\":\"telemetry_regs_finished\",\"success\":%s}\n",net_ok?"true":"false");release_all();
}
static bool adc_wait_clear(uint32_t mask){
 for(unsigned i=0;i<100&&net_ok;i++){if(!(net_read(0x40012408)&mask))return true;busy_wait_us_32(10);}return false;
}
static void telemetry_mcu_adc(void){
 if(!halted_mdio||!prepared||!attach_held()){puts("{\"error\":\"need_halted_mcu\"}");return;}
 if(!(net_read(0xe000edf0)&0x20000)){puts("{\"error\":\"mcu_running\"}");release_all();return;}
 uint32_t start=time_us_32();
 uint32_t cfg0=net_read(0x40021004),cfg2=net_read(0x40021030),apb=net_read(0x40021018);
 uint32_t am=net_read(0x48000000),bm=net_read(0x48000400);
 net_write(0x40021018,apb|0x200);
 const uint32_t a[]={0x40012404,0x40012408,0x4001240c,0x40012410,0x4001242c,0x40012430,0x40012434};
 uint32_t saved[7];for(unsigned i=0;i<7;i++)saved[i]=net_read(a[i]);
 bool success=net_ok&&(saved[1]&1)==0; // Do not reconfigure a previously active ADC.
 if(success){
  net_write(0x40021004,(cfg0&~(3u<<14))|(3u<<14));
  net_write(0x40021030,(cfg2&~((1u<<31)|(1u<<16)))|(1u<<8));
  net_write(0x48000000,am|(3u<<4)); // PA2 analog; SPI and SWD pins unchanged.
  net_write(0x48000400,bm|15u); // PB0/PB1 analog; MDC/MDIO pins unchanged.
  net_write(0x40012404,0);net_write(0x40012408,1u|(1u<<23));sleep_ms(2);
  net_write(0x40012408,1u|(1u<<23)|8u);success=adc_wait_clear(8);
  net_write(0x40012408,1u|(1u<<23)|4u);success=success&&adc_wait_clear(4);
  net_write(0x4001240c,0x07ffffff);net_write(0x40012410,0x3fffffff);
  net_write(0x4001242c,0);net_write(0x40012430,0);
  uint32_t ctl=1u|(1u<<23)|(7u<<17)|(1u<<20);
  const unsigned chans[]={2,8,9,16,17};
  for(unsigned k=0;k<5&&success&&net_ok;k++){
   unsigned ch=chans[k],lo=4095,hi=0,count=0;uint32_t sum=0;
   net_write(0x40012434,ch);
   for(unsigned j=0;j<20&&net_ok;j++){
    net_read(0x4001244c);net_write(0x40012400,0);net_write(0x40012408,ctl|(1u<<22));
    bool done=false;for(unsigned n=0;n<100&&net_ok;n++){if(net_read(0x40012400)&2){done=true;break;}busy_wait_us_32(10);}
    if(!done){success=false;break;}
    unsigned v=net_read(0x4001244c)&4095;
    if(j>=4){if(v<lo)lo=v;if(v>hi)hi=v;sum+=v;count++;}
   }
   printf("{\"kind\":\"mcu_adc_sample\",\"channel\":%u,\"min\":%u,\"max\":%u,\"sum\":%lu,\"count\":%u,\"adc_resolution_bits\":12,\"sample_cycles\":239.5}\n",ch,lo,hi,sum,count);
  }
 }
 bool conversions_ok=success&&net_ok;
 dp_write(0,0x1e);net_ok=true;
 net_write(0x40012408,0);
 for(unsigned i=0;i<7;i++)if(i!=1)net_write(a[i],saved[i]);
 net_write(0x40012408,saved[1]);
 bool restored=true;for(unsigned i=0;i<7;i++)restored=net_read(a[i])==saved[i]&&restored;
 net_write(0x48000000,am);net_write(0x48000400,bm);net_write(0x40021004,cfg0);net_write(0x40021030,cfg2);net_write(0x40021018,apb);
 restored=restored&&net_read(0x48000000)==am&&net_read(0x48000400)==bm&&net_read(0x40021004)==cfg0&&net_read(0x40021030)==cfg2&&net_read(0x40021018)==apb&&net_ok;
 printf("{\"kind\":\"mcu_adc_finished\",\"success\":%s,\"configuration_restored\":%s,\"mcu_still_halted\":%s,\"rcu_cfg0_before\":\"%08lx\",\"rcu_cfg2_before\":\"%08lx\",\"elapsed_us\":%lu,\"flash_written\":false}\n",conversions_ok?"true":"false",restored?"true":"false",(net_read(0xe000edf0)&0x20000)?"true":"false",cfg0,cfg2,time_us_32()-start);
 release_all();
}
static void telemetry_pico_adc(void){
 adc_init();adc_set_temp_sensor_enabled(true);adc_gpio_init(28);adc_gpio_init(29);sleep_ms(2);
 const unsigned chans[]={2,3,4};
 for(unsigned k=0;k<3;k++){
  adc_select_input(chans[k]);sleep_us(100);
  for(unsigned j=0;j<8;j++)adc_read();
  unsigned lo=4095,hi=0;uint32_t sum=0;
  for(unsigned j=0;j<128;j++){unsigned v=adc_read();if(v<lo)lo=v;if(v>hi)hi=v;sum+=v;sleep_us(10);}
  printf("{\"kind\":\"pico_adc_sample\",\"channel\":%u,\"min\":%u,\"max\":%u,\"sum\":%lu,\"count\":128,\"adc_reference_assumed_V\":3.3}\n",chans[k],lo,hi,sum);
 }
 adc_set_temp_sensor_enabled(false);
 gpio_init(28);gpio_set_dir(28,GPIO_IN);gpio_disable_pulls(28);
 printf("{\"kind\":\"pico_adc_finished\",\"core_clock_hz\":%lu,\"nrst\":%u,\"mcu_halted_mode\":%s}\n",clock_get_hz(clk_sys),gpio_get(6),halted_mdio?"true":"false");
}
