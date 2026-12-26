// Temporary RAM image: all four connector-facing GPIO are inputs only.
#include <stdio.h>
#include <stdint.h>
#include <inttypes.h>
#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"

enum { FIRST_PIN=10, PIN_COUNT=4 };
static volatile uint32_t rises[PIN_COUNT], falls[PIN_COUNT];
static volatile uint32_t last_edge[PIN_COUNT], min_dt[PIN_COUNT], max_dt[PIN_COUNT];

static void edge(uint pin, uint32_t events) {
    if (pin < FIRST_PIN || pin >= FIRST_PIN+PIN_COUNT) return;
    uint i=pin-FIRST_PIN;
    uint32_t now=time_us_32();
    if (events & GPIO_IRQ_EDGE_RISE) rises[i]++;
    if (events & GPIO_IRQ_EDGE_FALL) falls[i]++;
    if (last_edge[i]) {
        uint32_t dt=now-last_edge[i];
        if (dt<min_dt[i]) min_dt[i]=dt;
        if (dt>max_dt[i]) max_dt[i]=dt;
    }
    last_edge[i]=now;
}

static void clear_counts(void) {
    uint32_t state=save_and_disable_interrupts();
    for (uint i=0;i<PIN_COUNT;i++) {
        rises[i]=falls[i]=last_edge[i]=max_dt[i]=0;
        min_dt[i]=UINT32_MAX;
    }
    restore_interrupts(state);
}

static void report(void) {
    uint32_t r[PIN_COUNT], f[PIN_COUNT], lo[PIN_COUNT], hi[PIN_COUNT];
    uint32_t state=save_and_disable_interrupts();
    for (uint i=0;i<PIN_COUNT;i++) {
        r[i]=rises[i]; f[i]=falls[i]; lo[i]=min_dt[i]; hi[i]=max_dt[i];
    }
    uint32_t input=gpio_get_all();
    restore_interrupts(state);
    printf("{\"t_us\":%" PRIu64 ",\"mode\":\"INPUT\",\"levels\":[",time_us_64());
    for (uint i=0;i<PIN_COUNT;i++) printf("%s%u",i?",":"",(input>>(FIRST_PIN+i))&1u);
    printf("],\"rises\":[");
    for (uint i=0;i<PIN_COUNT;i++) printf("%s%" PRIu32,i?",":"",r[i]);
    printf("],\"falls\":[");
    for (uint i=0;i<PIN_COUNT;i++) printf("%s%" PRIu32,i?",":"",f[i]);
    printf("],\"min_edge_us\":[");
    for (uint i=0;i<PIN_COUNT;i++) printf("%s%" PRIu32,i?",":"",lo[i]==UINT32_MAX?0:lo[i]);
    printf("],\"max_edge_us\":[");
    for (uint i=0;i<PIN_COUNT;i++) printf("%s%" PRIu32,i?",":"",hi[i]);
    printf("]}\n");
}

int main(void) {
    // Configure the externally connected pins before starting USB.
    for (uint i=0;i<PIN_COUNT;i++) {
        gpio_init(FIRST_PIN+i);
        gpio_set_dir(FIRST_PIN+i,GPIO_IN);
        gpio_disable_pulls(FIRST_PIN+i);
    }
    clear_counts();
    for (uint i=0;i<PIN_COUNT;i++) {
        gpio_set_irq_enabled_with_callback(FIRST_PIN+i,
            GPIO_IRQ_EDGE_RISE|GPIO_IRQ_EDGE_FALL,true,edge);
    }
    stdio_init_all();
    absolute_time_t next=make_timeout_time_ms(1000);
    while (true) {
        int c=getchar_timeout_us(1000);
        if (c=='z') {clear_counts(); puts("COUNTERS_CLEARED");}
        if (c=='s' || c=='?') report();
        if (time_reached(next)) {report(); next=make_timeout_time_ms(1000);}
    }
}
