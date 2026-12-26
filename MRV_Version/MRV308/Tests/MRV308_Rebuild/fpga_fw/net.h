/* MRV308_Rebuild soft-CPU firmware: Ethernet/ARP/IPv4/ICMP/UDP layer, shared state.
 * Behaviour follows the RTL engines it replaces (rtl/ref, rtl/icmp_engine.v, udp_mailbox.v). */
#ifndef NET_H
#define NET_H
#include <stdint.h>
#include "soc.h"

#define HOSTNAME     "MRV308_Rebuild"
#define HOSTNAME_LEN 14u

extern uint8_t  my_mac[6];
extern uint32_t my_ip, my_mask, my_gw;     /* active address; my_ip == 0: none */
extern uint32_t now_ms;                    /* monotonic milliseconds (net_time) */
uint32_t now_us(void);
void net_time(void);

/* firmware counters in the window from W_CNT (24-bit, as the RTL counters were) */
enum { C_ARP_FAIL, C_IP_BAD_HDR, C_IP_BAD_CSUM, C_UDP_RX, C_UDP_NOPORT, C_TCP_RX, C_TCP_BAD,
       C_TCP_NOSLOT, C_TCP_OOO, C_TCP_TX, C_TCP_RST, C_TCP_RETX, C_TCP_BUSY, C_TCP_BUSY_DROP,
       C_TCP_ACCEPT, C_SLOW_BUSY, C_SPI_HW, C_IP_OTHER };
void cnt_inc(unsigned i);
void wcnt_inc(uint32_t addr);              /* any 24-bit counter word in the window */

/* ---- received frame (in the RX ring) */
typedef struct { uint32_t base; uint16_t len; uint16_t hwsum; } frame_t;
static inline uint8_t  fb(const frame_t *f, unsigned i) { return rx_byte(f->base + i); }
uint16_t fb16(const frame_t *f, unsigned i);
uint32_t fb32(const frame_t *f, unsigned i);
uint32_t csum_frame(const frame_t *f, unsigned from, unsigned n, uint32_t s);  /* from even */

/* ---- one's complement sums */
static inline uint32_t csum16(uint32_t s, uint32_t w) { return s + (w & 0xFFFFu); }
static inline uint32_t csum32(uint32_t s, uint32_t w) { return s + (w >> 16) + (w & 0xFFFFu); }
static inline uint16_t csum_fold(uint32_t s)
{
    while (s >> 16) s = (s & 0xFFFFu) + (s >> 16);
    return (uint16_t)s;
}

/* ---- transmit: build in a TX buffer slot, then send */
int  tx_begin(void);                       /* free slot (waits for the hardware) */
void tx_send(int s, unsigned len);
void tx8(int s, unsigned i, uint32_t v);
void tx16(int s, unsigned i, uint32_t v);
void tx32(int s, unsigned i, uint32_t v);
void tx_eth(int s, const uint8_t *dst, uint16_t type);
void tx_ip(int s, uint32_t dst, uint8_t proto, unsigned l4_len);   /* IP header at 14..33 */
extern const uint8_t mac_bcast[6];

/* ---- ARP */
int  arp_lookup(uint32_t ip, uint8_t *mac);   /* next hop resolved: 1; else request sent, 0 */
uint32_t next_hop(uint32_t ip);
void arp_learn(uint32_t ip, const uint8_t *mac);
void arp_flush(void);

/* ---- UDP send with checksum; payload copied by the callback-free helpers below */
void udp_header(int s, uint16_t sport, uint16_t dport, unsigned plen, uint16_t sum);
uint32_t udp_pseudo(uint32_t src, uint32_t dst, unsigned ulen);

void net_init(void);
void net_reset(void);
void net_poll_rx(unsigned max_frames);
void ping_cmd(unsigned code);
void ping_tick(void);
void mbx_cmd(unsigned code);
void mbx_tick(void);
#endif
