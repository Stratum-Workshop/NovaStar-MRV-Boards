/* MRV308_Rebuild - GD32 side of the FPGA SPI register link.
 * STATUS: written offline 2026-12-03, not compiled.
 * Addresses mirror the REGISTER MAP header of rtl/mrv308_rebuild_top.v (authoritative). */
#ifndef FPGA_LINK_H
#define FPGA_LINK_H
#include <stdint.h>
#include <stddef.h>

/* identity / status */
#define FR_MAGIC        0x0000u   /* "MRB1" */
#define FR_BUILD_ID     0x0004u
#define FR_BUILD_UNIX   0x0008u
#define FR_FEATURES     0x000Cu   /* {FEATURES16, STATIC_LE16} */
#define FR_STATIC2      0x0010u   /* {EBR8, PLL8, RESET_EPOCH16} */
#define FR_CLOCK        0x0014u   /* {CLOCK_STATUS8,...}; write clears sticky bits */
#define FR_UPTIME       0x0018u   /* pair, 8 bytes */
#define FR_SNAP_UPTIME  0x0020u   /* 8 bytes */
#define FR_EVENTS       0x0028u
/* network config */
#define FR_MAC_HI       0x0100u
#define FR_MAC_LO_CTL   0x0104u   /* {MAC[15:0], NET_CTRL8, HOSTNAME_LEN8} */
#define FR_NET_CTRL     0x0106u
#define FR_HOSTNAME     0x0108u   /* 32 bytes, read only */
#define FR_STATIC_IP    0x0128u
#define FR_STATIC_MASK  0x012Cu
#define FR_STATIC_GW    0x0130u
#define FR_BOOT_COUNT   0x0134u   /* 16-bit, high half */
#define NET_EN          0x01u
#define NET_STATIC_FB   0x02u
#define NET_STATIC_ONLY 0x04u
#define NET_LINK        0x08u
#define NET_SPEED_SHIFT 4
#define NET_FDX         0x40u
/* DHCP status */
#define FR_DHCP_STATE   0x0140u   /* {STATE8, ADDR_SOURCE8, 0} */
#define FR_IP           0x0144u
#define FR_MASK         0x0148u
#define FR_GW           0x014Cu
#define FR_DNS          0x0150u
#define FR_NTP          0x0154u
#define FR_SERVER       0x0158u
#define FR_LEASE        0x015Cu
#define FR_T1_LEFT      0x0160u
#define FR_T2_LEFT      0x0164u
#define FR_LEASE_LEFT   0x0168u
#define FR_DHCP_CNT     0x016Cu   /* 6 words: DISCOVER, OFFER, REQUEST, ACK, NAK, BAD */
#define FR_ICMP_CNT     0x072Cu   /* 5 words, 24-bit: ECHO_RX, ECHO_TX, DROP_BUSY, DROP_OVERSIZE, DROP_BADSUM */
/* counters */
#define FR_COUNTERS     0x0200u   /* 25 words, see cnt_word in the top level */
#define FR_NCOUNTERS    25
/* TCP */
#define FR_TCP_SLOT(n)  (0x0400u + 8u * (n))   /* {STATE8, FLAGS8, RX_AVAIL16}, {TX_FREE16, 0} */
#define FR_TCP_WIN      0x0440u
#define FR_TCP_CMD_IP   0x0480u
#define FR_TCP_CMD_PORTS 0x0484u  /* {CMD_PORT, CMD_LPORT} */
#define FR_TCP_FP_SND   0x0488u
#define FR_TCP_FP_RCV   0x048Cu
#define FR_TCP_COMMIT   0x0490u
#define FR_TCP_CMD      0x0491u
#define FR_TCP_CMD_BUSY 0x0492u
#define FR_TCP_PORTS    0x0500u   /* {HTTP_PORT, IPERF_PORT} */
#define FR_TCP_LISTEN   0x0504u   /* b0 http, b1 iperf, b2 data_expect */
#define FR_TCP_IDLE     0x0508u
#define FR_TCP_RTO      0x050Cu
#define FR_TCP_FIFO(n)  (0x1000u + 0x100u * (n))
#define TCP_CMD_CLOSE 1
#define TCP_CMD_ABORT 2
#define TCP_CMD_CONNECT 3
#define TCP_CMD_ACKEV 4
#define TCP_CMD_SELECT 5
#define TCP_CMD_FP_HANDOFF 6
#define TCP_CMD_FP_RESUME 7
#define TCP_ST_CLOSED 0
#define TCP_ST_EST    3
#define TCP_ST_CLOSE_WAIT 6
#define TCP_F_FIN     0x01
#define TCP_F_RST     0x02
#define TCP_F_TIMEOUT 0x04
#define TCP_F_CONN    0x10
#define TCP_F_CLOSED  0x20
/* UDP mailbox */
#define FR_MBX_PORTS    0x0600u
#define FR_MBX_RX_STAT  0x0604u   /* {FULL8, 0, LEN16} */
#define FR_MBX_RX_IP    0x0608u
#define FR_MBX_RX_PORTS 0x060Cu   /* {PEER_PORT, LOCAL_PORT} */
#define FR_MBX_RX_DONE  0x0610u
#define FR_MBX_TX_IP    0x0614u
#define FR_MBX_TX_PORTS 0x0618u   /* {PEER_PORT, LOCAL_PORT} */
#define FR_MBX_TX_GO    0x061Cu   /* write: go; read {0, BUSY8, LEN16} */
#define FR_MBX_FIFO     0x1800u
/* ping */
#define FR_PING_TARGET  0x0700u
#define FR_PING_ID_SIZE 0x0704u
#define FR_PING_CNT_INT 0x0708u
#define FR_PING_TIMEOUT 0x070Cu
#define FR_PING_GO      0x0710u
#define FR_PING_STOP    0x0711u
#define FR_PING_BUSY    0x0712u
#define FR_PING_SENT    0x0714u   /* {SENT, RECEIVED} */
#define FR_PING_RES     0x071Cu   /* {COUNT8, 0, SEQ16} */
#define FR_PING_RTT     0x0720u
#define FR_PING_POP     0x0724u
/* fast path */
#define FR_FP_MODE      0x0800u   /* {MODE8, FLAGS8, PEER_WS8, 0} */
#define FR_FP_PEER_MAC  0x0804u   /* 6 bytes */
#define FR_FP_PEER_IP   0x080Cu
#define FR_FP_PORTS     0x0810u   /* {LPORT, PPORT} */
#define FR_FP_SND       0x0814u
#define FR_FP_RCV       0x0818u
#define FR_FP_MSS_WND   0x081Cu
#define FR_FP_UDP_LEN   0x0820u
#define FR_FP_RATE      0x0824u
#define FR_FP_WIN_CAP   0x0828u
#define FR_FP_MAX_MS    0x082Cu
#define FR_FP_SEC0      0x0830u
#define FR_FP_ENABLE    0x0834u
#define FR_FP_STOP      0x0835u
#define FR_FP_STATE     0x0840u   /* {STATE8, REASON8, 0} */
#define FR_FP_SND_UNA   0x0844u
#define FR_FP_SND_MAX   0x0848u
#define FR_FP_RCV_NXT   0x084Cu
#define FR_FP_TX_PAY    0x0850u   /* pair */
#define FR_FP_RX_PAY    0x0858u   /* pair */
#define FR_FP_STATS     0x0860u   /* 12 words: TX_FRAMES RETX FAST_RETX RTO TX_BUSY RX_FRAMES RX_OOO RX_BAD UDP_PK UDP_LOST UDP_OOO JITTER */
#define FR_FP_SEEN_MAC  0x0890u   /* {VALID8, 0, MAC[47:32]}, MAC[31:0]: next-hop MAC of FP_PEER_IP */

#define FPGA_MAGIC      0x4D524231u

void     fpga_read(uint16_t addr, uint8_t *buf, size_t n);
void     fpga_write(uint16_t addr, const uint8_t *buf, size_t n);
uint8_t  fpga_rd8(uint16_t addr);
uint16_t fpga_rd16(uint16_t addr);
uint32_t fpga_rd32(uint16_t addr);
uint64_t fpga_rd64(uint16_t addr);           /* 8-byte pair read from its base */
void     fpga_wr8(uint16_t addr, uint8_t v);
void     fpga_wr16(uint16_t addr, uint16_t v);
void     fpga_wr32(uint16_t addr, uint32_t v);
uint8_t  fpga_events(void);                  /* SPI command 0x3C: read and clear sticky bits */
void     fpga_snapshot(void);                /* SPI command 0x5A */
int      fpga_tcp_cmd(unsigned slot, unsigned code);   /* waits for CMD_BUSY to clear; 0 = ok */

#endif
