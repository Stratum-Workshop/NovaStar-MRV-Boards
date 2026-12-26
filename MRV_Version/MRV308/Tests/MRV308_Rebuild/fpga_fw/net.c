/* MRV308_Rebuild soft-CPU firmware: Ethernet, ARP, IPv4, ICMP (echo + ping client), UDP
 * dispatch, GD32 mailbox. Replaces verilog-ethernet udp_complete, icmp_engine.v and
 * udp_mailbox.v (docs/01 §8.5). */
#include "net.h"
#include "dhcp.h"
#include "tcp.h"
#include "fw.h"

uint8_t  my_mac[6];
uint32_t my_ip, my_mask, my_gw;
uint32_t now_ms;
const uint8_t mac_bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static uint32_t last_us;
static uint16_t ip_id;

uint32_t now_us(void) { return io_rd(IO_US_LO); }
void net_time(void)
{
    uint32_t u = now_us();
    while ((uint32_t)(u - last_us) >= 1000u) { last_us += 1000u; now_ms++; }
}

void wcnt_inc(uint32_t a) { win_wr(a, (win_rd(a) + 1u) & 0xFFFFFFu); }
void cnt_inc(unsigned i) { wcnt_inc(W_CNT + 4u * i); }

uint16_t fb16(const frame_t *f, unsigned i) { return (uint16_t)((fb(f, i) << 8) | fb(f, i + 1)); }
uint32_t fb32(const frame_t *f, unsigned i) { return ((uint32_t)fb16(f, i) << 16) | fb16(f, i + 2); }
void tx8(int s, unsigned i, uint32_t v)  { tx_put(s, i, v); }
void tx16(int s, unsigned i, uint32_t v) { tx_put(s, i, v >> 8); tx_put(s, i + 1, v); }
void tx32(int s, unsigned i, uint32_t v) { tx16(s, i, v >> 16); tx16(s, i + 2, v); }

/* sum of n frame bytes from offset 'from' (from - 14 even: pairs as in the IP payload) */
uint32_t csum_frame(const frame_t *f, unsigned from, unsigned n, uint32_t s)
{
    unsigned i;
    for (i = 0; i + 1 < n; i += 2) s += fb16(f, from + i);
    if (n & 1u) s += (uint32_t)fb(f, from + n - 1) << 8;
    return s;
}

/* ------------------------------------------------------------------ transmit */
int tx_begin(void)
{
    static int nxt;
    for (;;) {
        uint32_t b = io_rd(IO_TX);
        if (!(b & (1u << nxt))) { int s = nxt; nxt ^= 1; return s; }
        if (!(b & (1u << (nxt ^ 1)))) return nxt ^ 1;
    }
}
void tx_send(int s, unsigned len) { io_wr(IO_TX, ((uint32_t)s << 16) | (len & 0x7FFu)); }

void tx_eth(int s, const uint8_t *dst, uint16_t type)
{
    unsigned i;
    for (i = 0; i < 6; i++) { tx8(s, i, dst[i]); tx8(s, 6 + i, my_mac[i]); }
    tx16(s, 12, type);
}

void tx_ip(int s, uint32_t dst, uint8_t proto, unsigned l4_len)
{
    uint32_t sum = 0x4500u + (20u + l4_len) + ip_id + 0x4000u + (0x4000u | proto);
    sum = csum32(csum32(sum, my_ip), dst);
    tx16(s, 14, 0x4500u); tx16(s, 16, 20u + l4_len); tx16(s, 18, ip_id); tx16(s, 20, 0x4000u);
    tx16(s, 22, 0x4000u | proto); tx16(s, 24, (uint16_t)~csum_fold(sum));
    tx32(s, 26, my_ip); tx32(s, 30, dst);
    ip_id++;
}

uint32_t udp_pseudo(uint32_t src, uint32_t dst, unsigned ulen)
{
    return csum32(csum32(17u + ulen, src), dst);
}

void udp_header(int s, uint16_t sport, uint16_t dport, unsigned plen, uint16_t sum)
{
    tx16(s, 34, sport); tx16(s, 36, dport); tx16(s, 38, 8u + plen); tx16(s, 40, sum);
}

/* ------------------------------------------------------------------ ARP */
#define ARP_N 8
static struct { uint32_t ip; uint8_t mac[6]; uint32_t t; } arp[ARP_N];
static struct { uint32_t ip; uint32_t t; uint8_t tries; } areq[4];

uint32_t next_hop(uint32_t ip)
{
    if (ip == 0xFFFFFFFFu || ((ip ^ my_ip) & my_mask) == 0) return ip;
    return my_gw;
}

void arp_learn(uint32_t ip, const uint8_t *mac)
{
    unsigned i, k = 0, j;
    if (!ip) return;
    for (i = 0; i < ARP_N; i++) if (arp[i].ip == ip) { k = i; goto set; }
    for (i = 0; i < ARP_N; i++) if ((uint32_t)(now_ms - arp[i].t) > (uint32_t)(now_ms - arp[k].t) || !arp[i].ip) { k = i; if (!arp[i].ip) break; }
set:
    arp[k].ip = ip; arp[k].t = now_ms;
    for (j = 0; j < 6; j++) arp[k].mac[j] = mac[j];
    for (i = 0; i < 4; i++) if (areq[i].ip == ip) areq[i].ip = 0;
}

void arp_flush(void)
{
    unsigned i;
    for (i = 0; i < ARP_N; i++) arp[i].ip = 0;
    for (i = 0; i < 4; i++) areq[i].ip = 0;
}

static void arp_send(uint16_t op, const uint8_t *tha, uint32_t tpa)
{
    int s = tx_begin(); unsigned i;
    tx_eth(s, op == 1 ? mac_bcast : tha, 0x0806);
    tx16(s, 14, 1); tx16(s, 16, 0x0800); tx8(s, 18, 6); tx8(s, 19, 4); tx16(s, 20, op);
    for (i = 0; i < 6; i++) { tx8(s, 22 + i, my_mac[i]); tx8(s, 32 + i, op == 1 ? 0 : tha[i]); }
    tx32(s, 28, my_ip); tx32(s, 38, tpa);
    tx_send(s, 42);
}

int arp_lookup(uint32_t ip, uint8_t *mac)
{
    unsigned i, j;
    if (ip == 0xFFFFFFFFu) { for (j = 0; j < 6; j++) mac[j] = 0xFF; return 1; }
    for (i = 0; i < ARP_N; i++)
        if (arp[i].ip == ip && (uint32_t)(now_ms - arp[i].t) < 300000u) {
            for (j = 0; j < 6; j++) mac[j] = arp[i].mac[j];
            return 1;
        }
    if (!ip || !my_ip) return 0;
    for (i = 0; i < 4; i++) if (areq[i].ip == ip) {
        if ((uint32_t)(now_ms - areq[i].t) >= 250u) {            /* repeat 4 times, then give up */
            if (++areq[i].tries > 4) { areq[i].ip = 0; cnt_inc(C_ARP_FAIL); return 0; }
            areq[i].t = now_ms; arp_send(1, mac_bcast, ip);
        }
        return 0;
    }
    for (i = 0; i < 4; i++) if (!areq[i].ip) break;
    if (i == 4) i = 0;
    areq[i].ip = ip; areq[i].t = now_ms; areq[i].tries = 1;
    arp_send(1, mac_bcast, ip);
    return 0;
}

static void arp_rx(const frame_t *f)
{
    uint8_t sha[6]; unsigned i; uint32_t sip, tip;
    if (f->len < 42 || fb16(f, 14) != 1 || fb16(f, 16) != 0x0800 || fb(f, 18) != 6 || fb(f, 19) != 4) return;
    for (i = 0; i < 6; i++) sha[i] = fb(f, 22 + i);
    sip = fb32(f, 28); tip = fb32(f, 38);
    if (!my_ip) return;
    if (tip == my_ip) {
        arp_learn(sip, sha);
        if (fb16(f, 20) == 1) arp_send(2, sha, sip);
    } else {
        for (i = 0; i < ARP_N; i++) if (arp[i].ip == sip && sip) { arp_learn(sip, sha); break; }
    }
}

/* ------------------------------------------------------------------ ping client */
#define PR_N 32
static struct {
    uint8_t  busy;
    uint32_t target, timeout_us, next_ms;
    uint16_t id, size, count, interval, sent, rcvd, late, dup, ovf;
    uint32_t t_send[32];
    uint16_t seq_of[32];
    uint8_t  st[32];                       /* 0 free, 1 waiting, 2 answered, 3 timed out */
    uint16_t r_seq[PR_N];
    uint32_t r_rtt[PR_N];
    uint8_t  rh, rn;
} pg;

static void ping_window(void)
{
    win_wr(W_PING_BUSY, (uint32_t)pg.busy << 8);
    win_wr(W_PING_SR, ((uint32_t)pg.sent << 16) | pg.rcvd);
    win_wr(W_PING_LD, ((uint32_t)pg.late << 16) | pg.dup);
    win_wr(W_PING_OVF, (uint32_t)pg.ovf << 16);
    if (pg.rn) {
        win_wr(W_PING_RES + 4, pg.r_rtt[pg.rh]);
        win_wr(W_PING_RES, ((uint32_t)pg.rn << 24) | pg.r_seq[pg.rh]);
    } else win_wr(W_PING_RES, 0);
}

static void ping_result(uint16_t seq, uint32_t rtt)
{
    if (pg.rn == PR_N) { pg.ovf++; return; }
    pg.r_seq[(pg.rh + pg.rn) % PR_N] = seq; pg.r_rtt[(pg.rh + pg.rn) % PR_N] = rtt; pg.rn++;
    fw_event(EV_PING);
}

void ping_cmd(unsigned code)
{
    unsigned i;
    if (code == Q_PING_GO) {
        uint32_t p;
        pg.target = win_rd(W_PING);
        p = win_rd(W_PING + 4);  pg.id = (uint16_t)(p >> 16); pg.size = (uint16_t)(p & 0x7FFu);
        p = win_rd(W_PING + 8);  pg.count = (uint16_t)((p >> 16) & 0x3FFu); pg.interval = (uint16_t)p;
        pg.timeout_us = win_rd(W_PING + 12);
        if (pg.size > 1024u) pg.size = 1024u;
        pg.sent = pg.rcvd = pg.late = pg.dup = pg.ovf = 0; pg.rh = pg.rn = 0;
        for (i = 0; i < 32; i++) pg.st[i] = 0;
        pg.next_ms = now_ms; pg.busy = pg.count != 0;
    } else if (code == Q_PING_STOP) {
        pg.busy = 0; fw_event(EV_PING);
    } else if (code == Q_PING_POP) {
        if (pg.rn) { pg.rh = (uint8_t)((pg.rh + 1) % PR_N); pg.rn--; }
    }
    ping_window();
}

static void ping_reply(uint32_t src, uint16_t id, uint16_t seq)
{
    unsigned k = seq & 31u;
    if (!pg.busy && !pg.sent) return;
    if (id != pg.id || src != pg.target || seq >= pg.sent || pg.seq_of[k] != seq) return;
    if (pg.st[k] == 1) {
        pg.st[k] = 2; pg.rcvd++;
        ping_result(seq, now_us() - pg.t_send[k]);
    } else if (pg.st[k] == 2) pg.dup++;
    else if (pg.st[k] == 3) pg.late++;
    ping_window();
}

void ping_tick(void)
{
    unsigned i, waiting = 0;
    uint8_t mac[6];
    if (!pg.busy) return;
    for (i = 0; i < 32; i++) if (pg.st[i] == 1) {
        if ((uint32_t)(now_us() - pg.t_send[i]) > pg.timeout_us) { pg.st[i] = 3; ping_result(pg.seq_of[i], 0xFFFFFFFFu); }
        else waiting = 1;
    }
    if (pg.sent < pg.count && (int32_t)(now_ms - pg.next_ms) >= 0) {
        unsigned k = pg.sent & 31u;
        int have = arp_lookup(next_hop(pg.target), mac);
        if (!have && (uint32_t)(now_ms - pg.next_ms) < 200u) return;   /* give ARP a moment */
        if (pg.st[k] == 1) { pg.st[k] = 3; ping_result(pg.seq_of[k], 0xFFFFFFFFu); }
        pg.seq_of[k] = pg.sent; pg.st[k] = 1; pg.t_send[k] = now_us();
        if (have) {
            int s = tx_begin(); unsigned n = 8u + pg.size;
            uint32_t sum = 0x0800u + pg.id + pg.sent;
            tx_eth(s, mac, 0x0800); tx_ip(s, pg.target, 1, n);
            tx16(s, 34, 0x0800); tx16(s, 36, (uint16_t)~csum_fold(sum)); tx16(s, 38, pg.id); tx16(s, 40, pg.sent);
            for (i = 0; i < pg.size; i++) tx8(s, 42 + i, 0);
            tx_send(s, 42 + pg.size);
        }
        pg.sent++; pg.next_ms += pg.interval;
        waiting = 1;
    }
    if (pg.sent >= pg.count && !waiting) { pg.busy = 0; fw_event(EV_PING); }
    ping_window();
}

/* ------------------------------------------------------------------ ICMP */
static void icmp_rx(const frame_t *f, unsigned o, unsigned n, uint32_t src, uint32_t l4, int to_me)
{
    uint8_t type = fb(f, o);
    if (n < 8) return;
    if (type == 8 && fb(f, o + 1) == 0) {
        unsigned i; int s;
        if (!to_me) return;
        wcnt_inc(W_ICMP_CNT);
        if (csum_fold(l4) != 0xFFFFu) { wcnt_inc(W_ICMP_CNT + 16); return; }
        if (n - 8u > 1024u) { wcnt_inc(W_ICMP_CNT + 12); return; }
        s = tx_begin();
        for (i = 0; i < 6; i++) { tx8(s, i, fb(f, 6 + i)); tx8(s, 6 + i, my_mac[i]); }
        tx16(s, 12, 0x0800);
        tx_ip(s, src, 1, n);
        tx16(s, 34, 0x0000);
        /* RFC 1624: HC' = ~(~HC + ~m + m'), m = 0x0800 (type 8), m' = 0 */
        tx16(s, 36, (uint16_t)~csum_fold((uint32_t)(uint16_t)~fb16(f, o + 2) + (uint16_t)~0x0800u));
        for (i = 4; i < n; i++) tx8(s, 34 + i, fb(f, o + i));
        tx_send(s, 34 + n);
        wcnt_inc(W_ICMP_CNT + 4);
    } else if (type == 0 && fb(f, o + 1) == 0 && csum_fold(l4) == 0xFFFFu) {
        ping_reply(src, fb16(f, o + 4), fb16(f, o + 6));
    }
}

/* ------------------------------------------------------------------ mailbox */
static uint8_t  mbx_go, mbx_full;
static uint32_t mbx_t0;

static void mbx_rx(const frame_t *f, unsigned o, unsigned ulen, uint32_t src)
{
    unsigned i, plen = ulen - 8u;
    if (mbx_full) { wcnt_inc(W_MBX_DROP); return; }
    if (plen > MBX_BYTES) { wcnt_inc(W_MBX_BAD); return; }
    for (i = 0; i < plen; i++) mbx_wr(i, fb(f, o + 8 + i));
    win_wr(W_MBX_RX + 4, src);
    win_wr(W_MBX_RX + 8, ((uint32_t)fb16(f, o) << 16) | fb16(f, o + 2));
    io_wr(IO_MBX_PTR, 1);
    win_wr(W_MBX_RX, (1u << 24) | plen);
    mbx_full = 1;
    fw_event(0);
}

void mbx_cmd(unsigned code)
{
    if (code == Q_MBX_DONE) { win_wr(W_MBX_RX, 0); mbx_full = 0; fw_event(0); }
    else if (code == Q_MBX_GO && !mbx_go) {
        mbx_go = 1; mbx_t0 = now_ms;
        win_wr(W_MBX_TX, 1u << 16);                            /* TX_BUSY */
        mbx_tick();
    }
}

void mbx_tick(void)
{
    uint32_t ip, ports, sum; unsigned len, i; uint8_t mac[6]; int s;
    if (!mbx_go) return;
    ip = win_rd(W_MBX_TX_IP); ports = win_rd(W_MBX_TX_PORTS);
    len = (io_rd(IO_MBX_PTR) >> 16) & 0x3FFu;
    if (len > MBX_BYTES) len = MBX_BYTES;
    if (!my_ip || !arp_lookup(next_hop(ip), mac)) {
        if ((uint32_t)(now_ms - mbx_t0) < 1500u) return;
        wcnt_inc(W_MBX_BAD);                                     /* unresolved: dropped */
    } else {
        s = tx_begin();
        tx_eth(s, mac, 0x0800); tx_ip(s, ip, 17, 8u + len);
        sum = udp_pseudo(my_ip, ip, 8u + len) + (ports >> 16) + (ports & 0xFFFFu) + 8u + len;
        for (i = 0; i < len; i++) {
            uint8_t b = mbx_rd(512u + i);
            tx8(s, 42 + i, b);
            sum += (i & 1u) ? b : (uint32_t)b << 8;
        }
        sum = (uint16_t)~csum_fold(sum);
        udp_header(s, (uint16_t)ports, (uint16_t)(ports >> 16), len, sum ? sum : 0xFFFFu);
        tx_send(s, 42 + len);
    }
    io_wr(IO_MBX_PTR, 2);
    win_wr(W_MBX_TX, 0);
    mbx_go = 0;
}

int mbx_level(void) { return mbx_full; }

/* ------------------------------------------------------------------ IPv4 / UDP dispatch */
static void ip_rx(const frame_t *f, int l2_bcast)
{
    unsigned ihl, tot, o, n;
    uint32_t src, dst, l4;
    uint8_t proto;
    int to_me;
    (void)l2_bcast;
    if (f->len < 34 || (fb(f, 14) >> 4) != 4) { cnt_inc(C_IP_BAD_HDR); return; }
    ihl = (fb(f, 14) & 15u) * 4u; tot = fb16(f, 16);
    if (ihl < 20 || tot < ihl || 14u + tot > f->len) { cnt_inc(C_IP_BAD_HDR); return; }
    if (csum_fold(csum_frame(f, 14, ihl, 0)) != 0xFFFFu) { cnt_inc(C_IP_BAD_CSUM); return; }
    if (fb16(f, 20) & 0x3FFFu) { cnt_inc(C_IP_BAD_HDR); return; }            /* fragment: dropped */
    proto = fb(f, 23); src = fb32(f, 26); dst = fb32(f, 30);
    if (src && src == io_rd(IO_FP_PEER_IP)) {                               /* fast-path next hop */
        io_wr(IO_FP_SEEN_LO, fb32(f, 8));
        io_wr(IO_FP_SEEN_HI, 0x80000000u | fb16(f, 6));
    }
    to_me = my_ip && dst == my_ip;
    if (!to_me && dst != 0xFFFFFFFFu && !(my_ip && dst == (my_ip | ~my_mask)) && !(proto == 17 && !my_ip)) return;
    /* L4 sum = hardware sum from byte 14 (header sums to 0xFFFF) minus the Ethernet padding */
    l4 = f->hwsum;
    if (f->len > 14u + tot) {
        unsigned p = 14u + tot, np = f->len - p; uint32_t ps = 0;
        if (tot & 1u) { ps = fb(f, p); p++; np--; }
        ps = csum_frame(f, p, np, ps);
        l4 += (uint16_t)~csum_fold(ps);
    }
    o = 14u + ihl; n = tot - ihl;
    if (proto == 1) icmp_rx(f, o, n, src, l4, to_me);
    else if (proto == 17) {
        unsigned ulen, dport; uint32_t ports;
        if (n < 8 || (ulen = fb16(f, o + 4)) != n) { cnt_inc(C_IP_BAD_HDR); return; }
        if (fb16(f, o + 6) && csum_fold(l4 + udp_pseudo(src, dst, ulen)) != 0xFFFFu) { cnt_inc(C_IP_BAD_CSUM); return; }
        cnt_inc(C_UDP_RX);
        dport = fb16(f, o + 2); ports = win_rd(W_MBX_PORTS);
        if (dport == 68) dhcp_rx(f, o, ulen, src);
        else if (to_me && dport && (dport == (ports >> 16) || dport == (ports & 0xFFFFu))) mbx_rx(f, o, ulen, src);
        else cnt_inc(C_UDP_NOPORT);
    } else if (proto == 6) {
        if (to_me) tcp_rx(f, o, n, src, l4);
    } else cnt_inc(C_IP_OTHER);
}

static void eth_rx(const frame_t *f)
{
    unsigned i; int bc = 1, me = 1; uint16_t type;
    if (f->len < 14) return;
    for (i = 0; i < 6; i++) { uint8_t d = fb(f, i); if (d != 0xFF) bc = 0; if (d != my_mac[i]) me = 0; }
    if (!bc && !me) return;
    type = fb16(f, 12);
    if (type == 0x0806) arp_rx(f);
    else if (type == 0x0800) ip_rx(f, bc);
}

void net_poll_rx(unsigned max)
{
    while (max--) {
        uint32_t head = io_rd(IO_RX_HEAD), tail = io_rd(IO_RX_TAIL), d = (head - tail) & 0x7FFu, w, h;
        frame_t fr;
        if (d == 0 || d >= 1024u) return;
        w = tail & 0x3FFu; h = rx_word(w * 4u);
        if (h == 0) { io_wr(IO_RX_TAIL, (tail & 0x400u) ^ 0x400u); continue; }   /* wrap marker */
        fr.base = (w + 1u) * 4u; fr.len = (uint16_t)(h >> 16); fr.hwsum = (uint16_t)h;
        eth_rx(&fr);
        io_wr(IO_RX_TAIL, (tail + 1u + ((fr.len + 3u) >> 2)) & 0x7FFu);
    }
}

void net_init(void)
{
    last_us = now_us();
    pg.busy = 0; pg.rn = 0; ping_window();
    mbx_go = 0; mbx_full = 0;
}

void net_reset(void)
{
    arp_flush();
    pg.busy = 0; pg.rn = 0; pg.sent = 0; ping_window();
    if (mbx_go) { io_wr(IO_MBX_PTR, 2); mbx_go = 0; }
    win_wr(W_MBX_TX, 0); win_wr(W_MBX_RX, 0); mbx_full = 0;
}
