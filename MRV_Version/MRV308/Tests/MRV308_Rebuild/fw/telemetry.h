/* MRV308_Rebuild - telemetry acquisition and the /api/s document (MON-01..10, WEB-05). */
#ifndef TELEMETRY_H
#define TELEMETRY_H
#include <stdint.h>
#include "jsonw.h"
#include "store.h"
#include "sntp.h"

typedef struct {
    uint64_t total;          /* canonical 64-bit total (MON-05) */
    uint32_t last_raw;
    uint8_t  bits;           /* FPGA counter width: 24 or 32 */
} ctr64_t;

typedef struct {
    uint16_t mean, mn, mx;   /* raw 12-bit */
    int8_t   err;            /* 0 ok, <0 acquisition fault */
} adc_ch_t;

typedef struct {
    /* time base */
    uint64_t now_us, prev_us;
    uint8_t  discontinuity;  /* poll gap > 10 s: deltas not trusted for this interval */
    /* FPGA */
    uint32_t build_id, build_unix, features, static2;
    uint8_t  clock_status;
    ctr64_t  c[25];          /* FR_COUNTERS block */
    ctr64_t  p[11];          /* protocol counters: DHCP x6 (FR_DHCP_CNT), ICMP x5 (FR_ICMP_CNT), 24-bit */
    uint32_t slow_busy_prev;
    uint32_t rx_bps, tx_bps; /* MAC traffic rate incl. preamble/IFG overhead, bit/s */
    uint32_t slow_busy_permille;
    /* DHCP / address */
    uint8_t  dhcp_state, addr_source;
    uint32_t ip, mask, gw, dns, ntp, server, lease, lease_left;
    /* PHY (filled by main from MDIO) */
    uint8_t  link, speed, fdx; uint16_t phy_raw; uint8_t phy_ok;
    /* MCU */
    uint8_t  cpu_busy; uint32_t stack_free; uint32_t reset_flags;
    /* analog */
    adc_ch_t a_pa2, a_pb0, a_pb1, a_temp, a_vref;
    uint64_t adc_t;
} telemetry_t;

extern telemetry_t tm;

void telemetry_init(void);
void telemetry_poll_1s(void);                       /* counters + ADC, about 5 ms */
void telemetry_render(jw_t *w, const cal_t *cal, const sntp_t *ntp, const config_t *cfg); /* /api/s */
void telemetry_render_id(jw_t *w, const config_t *cfg, const cal_t *cal);                 /* /api/id */
void telemetry_render_counters(jw_t *w);                                                   /* /api/ctr */
void telemetry_render_proto(jw_t *w);                                                      /* /api/ctr2 */
extern const char telemetry_meta_json[];            /* /api/meta, static, streamed from MCU Flash */
extern const unsigned telemetry_meta_len;
uint64_t board_us(void);                            /* FPGA monotonic uptime */

#endif
