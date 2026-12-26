// Dedicated FPGA JTAG. Existing SWD/SPI/NRST commands remain separate.
// Hardware-verified 2026-12-04 as bridge-6.0 (MRV308_Pico_JTAG_verified_20261204). bridge-6.1
// (2026-12-05) adds only the optional end-in-Pause argument of the I/D scan; without it every
// command behaves byte for byte as verified. The Pause variant is NOT yet hardware-verified.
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
  // "J I|D <bits> <hex> [P]": P ends the scan in IRPAUSE/DRPAUSE instead of IDLE (bridge-6.1).
  // The next scan from DRPAUSE then goes DREXIT2 -> DRSHIFT with no UPDATE or CAPTURE, which is
  // the SVF ENDDR DRPAUSE semantics HqFPGA's xist_bit2burstsvf relies on for LSC_BITSTREAM_BURST.
  int offset=0;
  if(sscanf(command+1,"%u %n",&count,&offset)!=1 || count<1 || count>4096){puts("{\"error\":\"jtag_scan_bits\"}");return;}
  const char *hex=command+1+offset;size_t digits=strcspn(hex," \t");
  const char *rest=hex+digits;while(*rest==' '||*rest=='\t')rest++;
  bool pause=false;if(*rest=='P'){pause=true;rest++;while(*rest==' '||*rest=='\t')rest++;}
  if(*rest){puts("{\"error\":\"jtag_scan_end_state\"}");return;}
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
  jt_move(pause?(op=='I'?JT_IRPAUSE:JT_DRPAUSE):JT_IDLE);
  unsigned ndigits=(count+3u)/4u;
  for(unsigned i=0;i<ndigits;i++)jt_hex[ndigits-1-i]="0123456789abcdef"[(jt_out[i/2]>>(4*(i&1)))&15];
  jt_hex[ndigits]=0;
  printf("{\"kind\":\"jtag_scan\",\"ir\":%s,\"bits\":%u,\"tdo\":\"%s\",\"state\":\"%s\"}\n",op=='I'?"true":"false",count,jt_hex,jt_names[jt_state]);return;
 }
 puts("{\"error\":\"jtag_unknown_command\"}");
}
