/* MRV308_Rebuild soft-CPU firmware: initialisation, GD32 command queue, main loop.
 * NET_CTRL b0 (written by the GD32 after MAC and configuration) starts the network stack;
 * clearing it stops and resets the stack, like the old rst_net. */
#include "net.h"
#include "dhcp.h"
#include "tcp.h"
#include "fw.h"

static uint8_t net_on;
static uint32_t last_ms;

void fw_event(unsigned set)
{
    io_wr(IO_EVENTS, (tcp_attention() ? 1u : 0u) | (mbx_level() ? 2u : 0u) | set);
}

static void defaults(void)
{
    unsigned i;
    if (io_rd(IO_RESTARTS) == 0) {                     /* a restart after a trap keeps the GD32's values */
        win_wr(W_MAC_HI, 0x024D5256u);
        win_wr(W_MAC_LO, 0x03080000u);
        win_wr(W_STATIC_IP, 0); win_wr(W_STATIC_MASK, 0xFFFFFF00u); win_wr(W_STATIC_GW, 0);
        win_wr(W_TCP_PORTS, (80u << 16) | 5201u);
        win_wr(W_TCP_LISTEN, 0);
        win_wr(W_TCP_IDLE, (5000u << 16) | 30000u);
        win_wr(W_TCP_RTO, (200u << 16) | (6u << 8));
        win_wr(W_MBX_PORTS, 0);
        win_wr(W_PING, 0); win_wr(W_PING + 4, (0x4D52u << 16) | 56u);
        win_wr(W_PING + 8, (4u << 16) | 1000u); win_wr(W_PING + 12, 1000000u);
        for (i = 0; i < 6; i++) win_wr(W_DHCP_CNT + 4 * i, 0);
        for (i = 0; i < 18; i++) if (i != C_SPI_HW) win_wr(W_CNT + 4 * i, 0);
        for (i = 0; i < 5; i++) win_wr(W_ICMP_CNT + 4 * i, 0);
        win_wr(W_MBX_BAD, 0); win_wr(W_MBX_DROP, 0);
    }
    for (i = 0; i < 32; i++) win_wr8(W_HOSTNAME + i, i < HOSTNAME_LEN ? (uint8_t)HOSTNAME[i] : 0);
    /* Publish readiness after every hostname byte is visible to the SPI master. */
    win_wr8(W_MAC_LO + 3, HOSTNAME_LEN);
}

static void load_mac(void)
{
    uint32_t hi = win_rd(W_MAC_HI), lo = win_rd(W_MAC_LO);
    my_mac[0] = (uint8_t)(hi >> 24); my_mac[1] = (uint8_t)(hi >> 16); my_mac[2] = (uint8_t)(hi >> 8);
    my_mac[3] = (uint8_t)hi; my_mac[4] = (uint8_t)(lo >> 24); my_mac[5] = (uint8_t)(lo >> 16);
}

static void cmd_queue(void)
{
    for (;;) {
        uint32_t q = io_rd(IO_CMDQ);
        unsigned code = (q >> 8) & 7u, data = q & 0xFFu;
        if (!(q & 0x80000000u)) break;
        switch (code) {
        case Q_TCP_CMD:   if (net_on) tcp_cmd(data); break;
        case Q_MBX_DONE: case Q_MBX_GO: mbx_cmd(code); break;
        case Q_PING_GO: case Q_PING_STOP: case Q_PING_POP: ping_cmd(code); break;
        default: break;                                /* TX_COMMIT: TX_CM is latched in hardware */
        }
    }
    io_wr(IO_CMD_DONE, 1);
}

void fw_init(void)
{
    defaults();
    net_init();
    tcp_reset();
    dhcp_reset();
    net_on = 0;
    last_ms = now_ms;
}

void fw_step(void)
{
    uint8_t ctl;
    net_time();
    ctl = win_rd8(W_MAC_LO + 2);
    if ((ctl & 1u) && !net_on) {
        load_mac(); arp_flush(); dhcp_reset(); tcp_reset(); net_on = 1;
    } else if (!(ctl & 1u) && net_on) {
        net_on = 0; net_reset(); dhcp_reset(); tcp_reset();
    }
    cmd_queue();
    if (net_on) net_poll_rx(4);
    else io_wr(IO_RX_TAIL, io_rd(IO_RX_HEAD));         /* network off: discard */
    if (now_ms != last_ms) {
        last_ms = now_ms;
        if (net_on) { dhcp_tick(); tcp_tick(); mbx_tick(); }
        ping_tick();
    }
    if (net_on) tcp_output();
    fw_event(0);
}

#ifndef HOST
int main(void)
{
    fw_init();
    for (;;) fw_step();
}
#endif
