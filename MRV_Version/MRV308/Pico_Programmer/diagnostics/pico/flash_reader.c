// RAM-only adapter. Use ONLY with MCU held in hardware reset and FPGA outputs high-Z.
// Hard-coded SPI commands: RDID 9F, RDSR 05, READ 03. No write-enable, erase,
// page program, status write, reset, unlock or protection commands exist here.
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "hardware/gpio.h"
#define SCK 1
#define MOSI 3
#define CS 5
#define MISO 7
#define USED ((1u<<SCK)|(1u<<MOSI)|(1u<<CS)|(1u<<MISO))
static uint8_t buffer[4096];
static void release(void) {
    gpio_put(CS,1);
    gpio_set_dir_in_masked(USED);
    for(unsigned i=0;i<30;i++)if(USED&(1u<<i))gpio_disable_pulls(i);
}
static void start(void) {
    gpio_init_mask(USED);gpio_set_dir_in_masked(USED);
    for(unsigned i=0;i<30;i++)if(USED&(1u<<i))gpio_disable_pulls(i);
    gpio_put(CS,1);gpio_set_dir(CS,GPIO_OUT);
    gpio_put(SCK,0);gpio_set_dir(SCK,GPIO_OUT);
    gpio_put(MOSI,0);gpio_set_dir(MOSI,GPIO_OUT);
    busy_wait_at_least_cycles(64);gpio_put(CS,0);busy_wait_at_least_cycles(64);
}
static uint8_t transfer(uint8_t value) {
    uint8_t in=0;
    for(int bit=7;bit>=0;bit--) {
        gpio_put(SCK,0);gpio_put(MOSI,(value>>bit)&1);busy_wait_at_least_cycles(32);
        gpio_put(SCK,1);busy_wait_at_least_cycles(32);
        in=(in<<1)|gpio_get(MISO);
    }
    gpio_put(SCK,0);return in;
}
static void identify(void) {
    uint8_t id[3];start();transfer(0x9f);for(int i=0;i<3;i++)id[i]=transfer(0xff);release();
    start();transfer(0x05);uint8_t status=transfer(0xff);release();
    printf("{\"kind\":\"flash_id\",\"jedec\":\"%02x%02x%02x\",\"status\":%u,\"gpio_oe_after\":%lu}\n",id[0],id[1],id[2],status,sio_hw->gpio_oe&USED);
}
static void read_flash(uint32_t address,uint32_t count) {
    if(count==0||count>sizeof(buffer)||address+count>0x1000000){puts("{\"error\":\"range\"}");return;}
    start();transfer(0x03);transfer(address>>16);transfer(address>>8);transfer(address);
    for(uint32_t i=0;i<count;i++)buffer[i]=transfer(0xff);
    release();
    printf("{\"kind\":\"flash_read\",\"address\":%lu,\"bytes\":%lu,\"gpio_oe_after\":%lu}\n",address,count,sio_hw->gpio_oe&USED);
    fwrite(buffer,1,count,stdout);fflush(stdout);puts("\n{\"kind\":\"flash_end\"}");
}
int main(void) {
    gpio_init_mask(USED);release();stdio_init_all();stdio_set_translate_crlf(&stdio_usb,false);
    char command[80];unsigned n=0;
    while(true) {
        int c=getchar_timeout_us(1000);
        if(c<0)continue;
        if(c=='\r'||c=='\n'){
            command[n]=0;
            if(command[0]=='?')puts("{\"kind\":\"flash_adapter\",\"storage\":\"RAM\",\"sck\":1,\"mosi\":3,\"cs\":5,\"miso\":7,\"opcodes\":[159,5,3],\"requires\":\"MCU_RESET_AND_FPGA_HIGH_Z\"}");
            else if(command[0]=='j')identify();
            else if(command[0]=='r'){unsigned long address,count;if(sscanf(command+1,"%lx %lu",&address,&count)==2)read_flash(address,count);}
            n=0;
        }else if(n<sizeof(command)-1)command[n++]=(char)c;
    }
}
