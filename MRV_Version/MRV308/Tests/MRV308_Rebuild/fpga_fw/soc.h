/* MRV308_Rebuild soft-CPU firmware: hardware interface of rtl/mrv_soc.v (docs/01 §8.7).
 * This header is the authoritative CPU memory map. Built with -DHOST it maps every region to
 * the C model in test/host_soc.c instead, so the protocol code runs in host unit tests. */
#ifndef SOC_H
#define SOC_H
#include <stdint.h>

/* ---- regions (byte offsets inside each region) */
#define RX_RING_BYTES   4096u         /* 0x3000_0000, read only; frame = header word + data      */
#define TX_SLOT_BYTES   2048u         /* 0x3000_1000 + slot * 0x800, write only (reads return 0) */
#define RING_BYTES      512u          /* 0x2000_0000 + n*0x400 (RX), + 0x200 (TX)                */
#define MBX_BYTES       512u          /* 0x2000_2000 (RX payload), 0x2000_2200 (TX payload)      */

/* ---- MMIO word offsets (0x4000_0000 + off) */
#define IO_RX_HEAD   0x00u   /* R  word pointer (11 bits, lap bit 10) of the next unwritten word  */
#define IO_RX_TAIL   0x04u   /* RW firmware read pointer, same format                           */
#define IO_TX        0x08u   /* W  {slot b16, len b10:0} send; R busy bits [1:0]                */
#define IO_US_LO     0x10u
#define IO_US_HI     0x14u
#define IO_CMDQ      0x18u   /* R  pops: b31 valid, b30 overflow, b10:8 code, b7:0 data         */
#define IO_CMD_DONE  0x1Cu   /* W  clears the pending bits once the queue is empty              */
#define IO_EVENTS    0x20u   /* W  b0 TCP flags level, b1 mailbox level, b2 ping*, b4 DHCP*     */
#define IO_LOCAL_IP  0x24u
#define IO_FP_SEEN_HI 0x28u  /* W  {valid b31, mac[47:32]}                                       */
#define IO_FP_SEEN_LO 0x2Cu
#define IO_MBX_PTR   0x30u   /* R  {tx_wr b25:16, rx_rd b9:0}; W b0 clear rx_rd, b1 clear tx_wr  */
#define IO_NET_CTRL  0x34u
#define IO_FP_PEER_IP 0x38u
#define IO_RESTARTS  0x3Cu
#define IO_PTR(n, k) (0x100u + 32u * (n) + 4u * (k))   /* k: 0 RX_WR, 1 RX_RD, 2 TX_WR, 3 TX_CM, 4 TX_UNA */
enum { P_RX_WR, P_RX_RD, P_TX_WR, P_TX_CM, P_TX_UNA };

/* command queue codes */
enum { Q_TX_COMMIT, Q_TCP_CMD, Q_MBX_DONE, Q_MBX_GO, Q_PING_GO, Q_PING_STOP, Q_PING_POP, Q_NET_CTRL };

/* ---- GD32 window: SPI byte addresses of the words the firmware keeps (docs/03 §2) */
#define W_MAC_HI     0x0100u
#define W_MAC_LO     0x0104u   /* {MAC[15:0], NET_CTRL, HOSTNAME_LEN} */
#define W_HOSTNAME   0x0108u
#define W_STATIC_IP  0x0128u
#define W_STATIC_MASK 0x012Cu
#define W_STATIC_GW  0x0130u
#define W_BOOT_COUNT 0x0134u
#define W_DHCP       0x0140u   /* {STATE, ADDR_SOURCE, 0, 0}; then IP, MASK, GW, DNS, NTP, SERVER, LEASE, T1, T2, LEFT */
#define W_DHCP_CNT   0x016Cu   /* DISCOVER_TX, OFFER_RX, REQUEST_TX, ACK_RX, NAK_RX, BAD_RX */
#define W_CNT        0x021Cu   /* firmware counters from here (see net.h) */
#define W_SLOT(n)    (0x0400u + 8u * (n))
#define W_TCP_WIN    0x0440u
#define W_TCP_CMD_IP 0x0480u
#define W_TCP_CMD_PORTS 0x0484u
#define W_TCP_FP_SND 0x0488u
#define W_TCP_FP_RCV 0x048Cu
#define W_TCP_PORTS  0x0500u
#define W_TCP_LISTEN 0x0504u
#define W_TCP_IDLE   0x0508u
#define W_TCP_RTO    0x050Cu
#define W_MBX_PORTS  0x0600u
#define W_MBX_RX     0x0604u   /* {RX_FULL, 0, LEN16}, PEER_IP, {PEER_PORT, LOCAL_PORT} */
#define W_MBX_TX_IP  0x0614u
#define W_MBX_TX_PORTS 0x0618u
#define W_MBX_TX     0x061Cu   /* {0, TX_BUSY, (TX_LEN from hardware)} */
#define W_MBX_BAD    0x0620u
#define W_MBX_DROP   0x0624u
#define W_PING       0x0700u   /* TARGET, {ID, SIZE}, {COUNT, INTERVAL_MS}, TIMEOUT_US */
#define W_PING_BUSY  0x0710u   /* {0, 0, BUSY, 0} */
#define W_PING_SR    0x0714u   /* {SENT16, RECEIVED16} */
#define W_PING_LD    0x0718u   /* {LATE16, DUP16} */
#define W_PING_RES   0x071Cu   /* {COUNT8, 0, SEQ16}, RTT32 */
#define W_PING_OVF   0x0728u
#define W_ICMP_CNT   0x072Cu   /* ECHO_RX, ECHO_TX, DROP_BUSY, DROP_OVERSIZE, DROP_BADSUM */

#ifdef HOST
extern uint32_t host_win[512];
extern uint8_t  host_rx[RX_RING_BYTES], host_tx[2][TX_SLOT_BYTES], host_ring[8][1024], host_mbx[1024];
uint32_t host_io_rd(uint32_t off);
void     host_io_wr(uint32_t off, uint32_t v);
#define io_rd(o)        host_io_rd(o)
#define io_wr(o, v)     host_io_wr((o), (v))
#define win_rd(a)       (host_win[((a) & 0x7FFu) >> 2])
#define win_wr(a, v)    (host_win[((a) & 0x7FFu) >> 2] = (v))
#define rx_byte(i)      (host_rx[(i) & 4095u])
#define rx_word(i)      ((uint32_t)host_rx[(i) & 4095u] | ((uint32_t)host_rx[((i) + 1) & 4095u] << 8) | \
                         ((uint32_t)host_rx[((i) + 2) & 4095u] << 16) | ((uint32_t)host_rx[((i) + 3) & 4095u] << 24))
#define tx_put(s, i, b) (host_tx[s][(i)] = (uint8_t)(b))
#define ring_rd(n, i)   (host_ring[n][(i) & 1023u])
#define ring_wr(n, i, b) (host_ring[n][(i) & 1023u] = (uint8_t)(b))
#define mbx_rd(i)       (host_mbx[(i) & 1023u])
#define mbx_wr(i, b)    (host_mbx[(i) & 1023u] = (uint8_t)(b))
#else
#define REG32(a)        (*(volatile uint32_t *)(a))
#define REG8(a)         (*(volatile uint8_t *)(a))
static inline uint32_t io_rd(uint32_t o) { return REG32(0x40000000u + o); }
static inline void io_wr(uint32_t o, uint32_t v) { REG32(0x40000000u + o) = v; }
#define win_rd(a)       REG32(0x10000000u + ((a) & 0x7FCu))
#define win_wr(a, v)    (REG32(0x10000000u + ((a) & 0x7FCu)) = (v))
#define rx_byte(i)      REG8(0x30000000u + ((i) & 4095u))
#define rx_word(i)      REG32(0x30000000u + ((i) & 4092u))
#define tx_put(s, i, b) (REG8(0x30001000u + (s) * 0x800u + (i)) = (uint8_t)(b))
#define ring_rd(n, i)   REG8(0x20000000u + (n) * 0x400u + ((i) & 1023u))
#define ring_wr(n, i, b) (REG8(0x20000000u + (n) * 0x400u + ((i) & 1023u)) = (uint8_t)(b))
#define mbx_rd(i)       REG8(0x20002000u + ((i) & 1023u))
#define mbx_wr(i, b)    (REG8(0x20002000u + ((i) & 1023u)) = (uint8_t)(b))
#endif

/* SPI byte address -> one byte of the window (SPI words are big-endian, so SPI byte a is
 * CPU byte a ^ 3). On the target this is a real byte store: it never rewrites the other
 * bytes of the word, which the GD32 may be writing at the same time. */
#ifdef HOST
static inline uint8_t win_rd8(uint32_t a) { return (uint8_t)(win_rd(a) >> (8u * (3u - (a & 3u)))); }
static inline void win_wr8(uint32_t a, uint8_t v)
{
    uint32_t sh = 8u * (3u - (a & 3u));
    win_wr(a, (win_rd(a) & ~(0xFFu << sh)) | ((uint32_t)v << sh));
}
#else
static inline uint8_t win_rd8(uint32_t a) { return REG8(0x10000000u + ((a ^ 3u) & 0x7FFu)); }
static inline void win_wr8(uint32_t a, uint8_t v) { REG8(0x10000000u + ((a ^ 3u) & 0x7FFu)) = v; }
#endif
#endif
