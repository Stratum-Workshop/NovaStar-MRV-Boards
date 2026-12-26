/* MRV308_Rebuild - netif. STATUS: written offline, not compiled. */
#include "netif.h"
#include "fpga_link.h"

void netif_poll(slot_status_t st[NSLOTS])
{
    uint8_t b[64]; unsigned i;
    fpga_read(FR_TCP_SLOT(0), b, sizeof b);
    for (i = 0; i < NSLOTS; i++) {
        const uint8_t *p = &b[8 * i];
        st[i].state = p[0]; st[i].flags = p[1];
        st[i].rx_avail = (uint16_t)(((p[2] << 8) | p[3]) & 0x3FF);
        st[i].tx_free  = (uint16_t)(((p[4] << 8) | p[5]) & 0x7FF);
    }
}

/* FIFO region: the SPI slave does not auto-increment, every byte pops / pushes one */
size_t netif_rx(unsigned slot, uint8_t *buf, size_t n) { if (n) fpga_read(FR_TCP_FIFO(slot), buf, n); return n; }
size_t netif_tx(unsigned slot, const uint8_t *buf, size_t n) { if (n) fpga_write(FR_TCP_FIFO(slot), buf, n); return n; }
void   netif_commit(unsigned slot) { fpga_wr8(FR_TCP_COMMIT, (uint8_t)slot); }
int    netif_cmd(unsigned slot, unsigned code) { return fpga_tcp_cmd(slot, code); }

int netif_connect(unsigned slot, uint32_t ip, uint16_t port, uint16_t lport)
{
    fpga_wr32(FR_TCP_CMD_IP, ip);
    fpga_wr32(FR_TCP_CMD_PORTS, ((uint32_t)port << 16) | lport);
    return fpga_tcp_cmd(slot, TCP_CMD_CONNECT);
}

void netif_select(unsigned slot, uint32_t *peer_ip, uint16_t *peer_port, uint16_t *local_port,
                  uint32_t *snd_nxt, uint32_t *rcv_nxt, uint16_t *peer_wnd, uint8_t *peer_ws,
                  uint16_t *peer_mss, uint8_t *our_ws)
{
    uint8_t b[32];
    (void)fpga_tcp_cmd(slot, TCP_CMD_SELECT);
    fpga_read(FR_TCP_WIN, b, 32);
#define W32(o) (((uint32_t)b[o] << 24) | ((uint32_t)b[o+1] << 16) | ((uint32_t)b[o+2] << 8) | b[o+3])
    *our_ws = b[2] & 1u; *peer_ws = b[3] & 15u;
    *peer_ip = W32(4);
    *peer_port = (uint16_t)((b[8] << 8) | b[9]); *local_port = (uint16_t)((b[10] << 8) | b[11]);
    *snd_nxt = W32(16); *rcv_nxt = W32(20);
    *peer_wnd = (uint16_t)((b[24] << 8) | b[25]); *peer_mss = (uint16_t)((b[26] << 8) | b[27]);
#undef W32
}

int mbx_rx(uint8_t *buf, size_t max, size_t *len, uint32_t *ip, uint16_t *pport, uint16_t *lport)
{
    uint8_t s[12]; uint16_t n;
    fpga_read(FR_MBX_RX_STAT, s, 12);
    if (!(s[0] & 1u)) return 0;
    n = (uint16_t)((s[2] << 8) | s[3]);
    *ip = ((uint32_t)s[4] << 24) | ((uint32_t)s[5] << 16) | ((uint32_t)s[6] << 8) | s[7];
    *pport = (uint16_t)((s[8] << 8) | s[9]); *lport = (uint16_t)((s[10] << 8) | s[11]);
    *len = (n > max) ? max : n;
    fpga_read(FR_MBX_FIFO, buf, *len);
    fpga_wr8(FR_MBX_RX_DONE, 1);                       /* release (also covers n > max) */
    return 1;
}

int mbx_tx(uint32_t ip, uint16_t pport, uint16_t lport, const uint8_t *buf, size_t n)
{
    if (n == 0 || n > 512) return -1;
    if (fpga_rd8(FR_MBX_TX_GO + 1)) return -2;         /* TX_BUSY */
    fpga_wr32(FR_MBX_TX_IP, ip);
    fpga_wr32(FR_MBX_TX_PORTS, ((uint32_t)pport << 16) | lport);
    fpga_write(FR_MBX_FIFO, buf, n);
    fpga_wr8(FR_MBX_TX_GO, 1);
    return 0;
}

void mbx_ports(uint16_t a, uint16_t b) { fpga_wr32(FR_MBX_PORTS, ((uint32_t)a << 16) | b); }
