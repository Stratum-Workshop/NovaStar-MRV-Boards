/* MRV308_Rebuild soft-CPU firmware: host (PC) model of rtl/mrv_soc.v as seen through soc.h.
 * Built with -DHOST together with the firmware sources and test_fw.c. It models what the
 * firmware relies on: RX frame ring (header word, wrap marker, lap bit), TX buffers (each send is
 * captured), the GD32 window, TCP ring pointers, mailbox pointers, command queue, µs counter.
 * It does not model SPI timing or the pending bits; tb/tb_mrv_soc.v covers those in RTL. */
#include <stdio.h>
#include <string.h>
#include "host_soc.h"

uint32_t host_win[512];
uint8_t  host_rx[RX_RING_BYTES], host_tx[2][TX_SLOT_BYTES], host_ring[8][1024], host_mbx[1024];

uint64_t hs_us;
uint32_t hs_rx_head, hs_rx_tail, hs_events, hs_local_ip, hs_fp_hi, hs_fp_lo, hs_net_ctrl, hs_fp_peer;
uint32_t hs_ptr[8][5];
uint32_t hs_mbx_rx_rd, hs_mbx_tx_wr;
unsigned hs_rx_drops;
static uint32_t q[16]; static unsigned q_n;

cap_t    cap[CAP_N];
unsigned cap_n;

uint32_t host_io_rd(uint32_t off)
{
    if (off >= 0x100u && off < 0x200u) return hs_ptr[(off - 0x100u) >> 5][((off >> 2) & 7u) % 5u];
    switch (off) {
    case IO_RX_HEAD: return hs_rx_head;
    case IO_RX_TAIL: return hs_rx_tail;
    case IO_TX:      return 0;                                 /* never busy */
    case IO_US_LO:   return (uint32_t)hs_us;
    case IO_US_HI:   return (uint32_t)(hs_us >> 32);
    case IO_CMDQ: {
        uint32_t v;
        if (!q_n) return 0;
        v = 0x80000000u | q[0];
        memmove(q, q + 1, (--q_n) * sizeof q[0]);
        return v;
    }
    case IO_EVENTS:  return hs_events;
    case IO_LOCAL_IP: return hs_local_ip;
    case IO_MBX_PTR: return (hs_mbx_tx_wr << 16) | hs_mbx_rx_rd;
    case IO_NET_CTRL: return hs_net_ctrl;
    case IO_FP_PEER_IP: return hs_fp_peer;
    case IO_RESTARTS: return 0;
    default: return 0;
    }
}

void host_io_wr(uint32_t off, uint32_t v)
{
    if (off >= 0x100u && off < 0x200u) {
        unsigned k = (off >> 2) & 7u;
        if (k < 5) hs_ptr[(off - 0x100u) >> 5][k] = v & 1023u;
        return;
    }
    switch (off) {
    case IO_RX_TAIL: hs_rx_tail = v & 0x7FFu; break;
    case IO_TX: {
        unsigned s = (v >> 16) & 1u, len = v & 0x7FFu;
        if (cap_n < CAP_N) { memcpy(cap[cap_n].b, host_tx[s], len); cap[cap_n].len = len; cap_n++; }
        memset(host_tx[s], 0xEE, sizeof host_tx[s]);           /* stale bytes must not leak into the next frame */
        break;
    }
    case IO_EVENTS: hs_events = (hs_events & 0x14u) | (v & 0x17u); break;   /* b0/b1 levels, b2/b4 sticky */
    case IO_LOCAL_IP: hs_local_ip = v; break;
    case IO_FP_SEEN_HI: hs_fp_hi = v; break;
    case IO_FP_SEEN_LO: hs_fp_lo = v; break;
    case IO_MBX_PTR: if (v & 1u) hs_mbx_rx_rd = 0; if (v & 2u) hs_mbx_tx_wr = 0; break;
    default: break;
    }
}

void hs_cmd(unsigned code, unsigned data) { if (q_n < 16) q[q_n++] = (code << 8) | (data & 0xFFu); }

/* RX writer of mrv_soc: header (len << 16 | sum from byte 14), data words, wrap marker when
 * fewer than 381 words would remain after the header. */
int hs_inject(const uint8_t *f, unsigned len)
{
    uint32_t s = 0, wp = hs_rx_head, used, i;
    for (i = 14; i + 1 < len; i += 2) s += ((uint32_t)f[i] << 8) | f[i + 1];
    if (len > 14 && (len - 14) & 1u) s += (uint32_t)f[len - 1] << 8;
    while (s >> 16) s = (s & 0xFFFFu) + (s >> 16);
    if (1023u - (wp & 0x3FFu) < 381u) {
        used = (wp - hs_rx_tail) & 0x7FFu;
        if (used + 1u >= 1024u) { hs_rx_drops++; return 0; }
        memset(host_rx + (wp & 0x3FFu) * 4u, 0, 4);
        wp = (wp & 0x400u) ^ 0x400u;
    }
    used = (wp - hs_rx_tail) & 0x7FFu;
    if (len > 1522u || used + 1u + (len + 3u) / 4u >= 1024u) { hs_rx_drops++; return 0; }
    {
        uint32_t h = (len << 16) | s, w = wp & 0x3FFu;
        host_rx[w * 4] = (uint8_t)h; host_rx[w * 4 + 1] = (uint8_t)(h >> 8);
        host_rx[w * 4 + 2] = (uint8_t)(h >> 16); host_rx[w * 4 + 3] = (uint8_t)(h >> 24);
        for (i = 0; i < len; i++) host_rx[((w + 1u) * 4u + i) & 4095u] = f[i];
    }
    hs_rx_head = (wp + 1u + (len + 3u) / 4u) & 0x7FFu;
    return 1;
}

void hs_reset(void)
{
    memset(host_win, 0, sizeof host_win); memset(host_rx, 0, sizeof host_rx);
    memset(host_ring, 0, sizeof host_ring); memset(host_mbx, 0, sizeof host_mbx);
    hs_rx_head = hs_rx_tail = 0; q_n = 0; cap_n = 0; hs_rx_drops = 0;
    memset(hs_ptr, 0, sizeof hs_ptr); hs_mbx_rx_rd = hs_mbx_tx_wr = 0;
    hs_us = 1000000u;
}
