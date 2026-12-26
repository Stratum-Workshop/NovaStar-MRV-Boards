/* MRV308_Rebuild - TCP slot rings and UDP mailbox over the FPGA register link. */
#ifndef NETIF_H
#define NETIF_H
#include <stdint.h>
#include <stddef.h>

#define NSLOTS 8
#define SLOT_IPERF_CTRL 6
#define SLOT_IPERF_DATA 7

typedef struct { uint8_t state, flags; uint16_t rx_avail, tx_free; } slot_status_t;

void   netif_poll(slot_status_t st[NSLOTS]);                  /* one 64-byte read */
size_t netif_rx(unsigned slot, uint8_t *buf, size_t n);      /* n <= rx_avail (caller) */
size_t netif_tx(unsigned slot, const uint8_t *buf, size_t n);/* n <= tx_free (caller) */
void   netif_commit(unsigned slot);
int    netif_cmd(unsigned slot, unsigned code);
int    netif_connect(unsigned slot, uint32_t ip, uint16_t port, uint16_t lport);
void   netif_select(unsigned slot, uint32_t *peer_ip, uint16_t *peer_port, uint16_t *local_port,
                    uint32_t *snd_nxt, uint32_t *rcv_nxt, uint16_t *peer_wnd, uint8_t *peer_ws,
                    uint16_t *peer_mss, uint8_t *our_ws);

/* UDP mailbox */
int    mbx_rx(uint8_t *buf, size_t max, size_t *len, uint32_t *ip, uint16_t *pport, uint16_t *lport);
int    mbx_tx(uint32_t ip, uint16_t pport, uint16_t lport, const uint8_t *buf, size_t n);
void   mbx_ports(uint16_t a, uint16_t b);

#endif
