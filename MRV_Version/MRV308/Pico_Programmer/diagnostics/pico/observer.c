// RAM-only MRV308 observer. No connector-facing output, pull, or interrupt.
// PIO executes only MOV ISR,PINS and PUSH. User corrected J12(2) to GP28.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"
#include "hardware/adc.h"
#include "hardware/structs/padsbank0.h"
#define MASK (0x3ffu | (1u<<28))
#define CAP_MAX 32768
static uint32_t samples[CAP_MAX];
static const uint8_t pins[]={0,1,2,3,4,5,6,7,8,9,28};
static uint32_t rises[11],falls[11],last_edge[11],min_dt[11],max_dt[11];
static uint32_t prev,window_start,loops;
static uint32_t offset,sm,channel;
static PIO pio=pio0;

static void reset_window(void) {
    memset(rises,0,sizeof(rises)); memset(falls,0,sizeof(falls));
    memset(last_edge,0,sizeof(last_edge));memset(max_dt,0,sizeof(max_dt));
    for(int i=0;i<11;i++) min_dt[i]=UINT32_MAX;
    loops=0;prev=gpio_get_all()&MASK;window_start=time_us_32();
}
static void metadata(void) {
    printf("{\"kind\":\"info\",\"version\":\"2.1-20261202\",\"storage\":\"RAM\",\"pins\":[0,1,2,3,4,5,6,7,8,9,28],\"mode\":\"INPUT_NO_PULL\",\"sys_hz\":%lu,\"gpio_oe\":%lu,\"commands\":\"? s c RATE WORDS b RATE WORDS u RATE WORDS a\"}\n",clock_get_hz(clk_sys),sio_hw->gpio_oe&MASK);
}
static void report(void) {
    uint32_t now=time_us_32();
    printf("{\"kind\":\"status\",\"t_us\":%lu,\"elapsed_us\":%lu,\"polls\":%lu,\"levels_mask\":%lu,\"gpio_oe\":%lu,\"rises\":[",now,now-window_start,loops,prev,sio_hw->gpio_oe&MASK);
    for(int i=0;i<11;i++) printf("%s%lu",i?",":"",rises[i]);
    printf("],\"falls\":[");for(int i=0;i<11;i++) printf("%s%lu",i?",":"",falls[i]);
    printf("],\"min_edge_us\":[");for(int i=0;i<11;i++) printf("%s%lu",i?",":"",min_dt[i]==UINT32_MAX?0:min_dt[i]);
    printf("],\"max_edge_us\":[");for(int i=0;i<11;i++) printf("%s%lu",i?",":"",max_dt[i]);
    printf("]}\n");reset_window();
}
static void capture(uint32_t rate,uint32_t count,bool packed,bool uart_trigger) {
    if(rate<100||rate>(packed?125000000:62500000)||count<1||count>CAP_MAX) {puts("{\"error\":\"range\"}");return;}
    pio_sm_set_enabled(pio,sm,false);pio_sm_clear_fifos(pio,sm);pio_sm_restart(pio,sm);
    pio_sm_config cfg=pio_get_default_sm_config();
    uint32_t entry=uart_trigger?offset+3:(packed?offset+2:offset);
    uint32_t wrap_entry=uart_trigger?offset+4:entry;
    sm_config_set_in_pins(&cfg,0);sm_config_set_wrap(&cfg,wrap_entry,packed?wrap_entry:entry+1);
    sm_config_set_in_shift(&cfg,true,packed,32);
    sm_config_set_clkdiv(&cfg,(float)clock_get_hz(clk_sys)/((packed?1.0f:2.0f)*rate));
    pio_sm_init(pio,sm,entry,&cfg);
    dma_channel_config dc=dma_channel_get_default_config(channel);
    channel_config_set_transfer_data_size(&dc,DMA_SIZE_32);
    channel_config_set_read_increment(&dc,false);channel_config_set_write_increment(&dc,true);
    channel_config_set_dreq(&dc,pio_get_dreq(pio,sm,false));
    dma_channel_configure(channel,&dc,samples,&pio->rxf[sm],count,true);
    uint32_t start=time_us_32();pio_sm_set_enabled(pio,sm,true);
    while(dma_channel_is_busy(channel)) {
        if(time_us_32()-start>6000000u) {
            pio_sm_set_enabled(pio,sm,false);dma_channel_abort(channel);
            puts("{\"error\":\"trigger_timeout\"}");reset_window();return;
        }
        tight_loop_contents();
    }
    pio_sm_set_enabled(pio,sm,false);
    uint32_t elapsed=time_us_32()-start;
    printf("{\"kind\":\"capture\",\"rate_hz\":%lu,\"count\":%lu,\"bytes\":%lu,\"format\":\"%s\",\"mask\":%lu,\"t_us\":%lu,\"elapsed_us\":%lu,\"gpio_oe\":%lu}\n",rate,packed?count*4:count,count*4,packed?"u8":"u32le",packed?255u:MASK,start,elapsed,sio_hw->gpio_oe&MASK);
    fwrite(samples,4,count,stdout);fflush(stdout);puts("\n{\"kind\":\"capture_end\"}");reset_window();
}
static void analog(void) {
    adc_init();adc_gpio_init(28);adc_select_input(2);
    uint32_t sum=0;uint16_t lo=4095,hi=0;
    for(int i=0;i<1024;i++){uint16_t x=adc_read();sum+=x;if(x<lo)lo=x;if(x>hi)hi=x;}
    gpio_init(28);gpio_set_dir(28,GPIO_IN);gpio_disable_pulls(28);
    printf("{\"kind\":\"adc28\",\"min\":%u,\"max\":%u,\"sum\":%lu,\"count\":1024,\"reference_assumed_V\":3.3,\"adc_cs\":%lu,\"adc_result\":%lu,\"pad28\":%lu,\"sio_gpio_in\":%lu}\n",lo,hi,sum,adc_hw->cs,adc_hw->result,padsbank0_hw->io[28],sio_hw->gpio_in);reset_window();
}
int main(void) {
    gpio_init_mask(MASK);gpio_set_dir_in_masked(MASK);
    for(int i=0;i<11;i++) gpio_disable_pulls(pins[i]);
    stdio_init_all();stdio_set_translate_crlf(&stdio_usb,false);
    sm=pio_claim_unused_sm(pio,true);channel=dma_claim_unused_channel(true);
    uint16_t code[]={pio_encode_mov(pio_isr,pio_pins),pio_encode_push(false,true),pio_encode_in(pio_pins,8),pio_encode_wait_gpio(false,4),pio_encode_in(pio_pins,8)};
    struct pio_program program={.instructions=code,.length=5,.origin=-1};
    offset=pio_add_program(pio,&program);
    char command[80];uint n=0;reset_window();
    while(true) {
        uint32_t v=gpio_get_all()&MASK,diff=v^prev;loops++;
        if(diff){uint32_t t=time_us_32();for(int i=0;i<11;i++)if(diff&(1u<<pins[i])){
            if(v&(1u<<pins[i])) rises[i]++;else falls[i]++;
            if(last_edge[i]){uint32_t dt=t-last_edge[i];if(dt<min_dt[i])min_dt[i]=dt;if(dt>max_dt[i])max_dt[i]=dt;}
            last_edge[i]=t;
        }prev=v;}
        int c=getchar_timeout_us(0);
        if(c>=0){if(c=='\n'||c=='\r'){
            command[n]=0;
            if(command[0]=='?')metadata();else if(command[0]=='s')report();else if(command[0]=='a')analog();
            else if(command[0]=='c'||command[0]=='b'||command[0]=='u'){unsigned long r=1000000,k=32768;if(sscanf(command+1,"%lu %lu",&r,&k)==2)capture(r,k,command[0]!='c',command[0]=='u');}
            n=0;
        }else if(n<sizeof(command)-1)command[n++]=(char)c;}
        if(stdio_usb_connected() && time_us_32()-window_start>=1000000) report();
    }
}
