/* MRV308_Rebuild soft-CPU firmware: host unit tests (run_host_tests.ps1).
 * The firmware sources are compiled for the PC with -DHOST; host_soc.c models mrv_soc. Each test
 * plays the peer: it builds frames with independent checksum code, injects them into the RX ring,
 * runs the main loop (fw_step) with simulated time, and checks the captured TX frames and the
 * GD32 window. Exit code 0 only if every check passes. */
#include <stdio.h>
#include <string.h>
#include "net.h"
#include "dhcp.h"
#include "tcp.h"
#include "fw.h"
#include "host_soc.h"
#include "busy503.h"

static unsigned checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ------------------------------------------------------------------ constants */
static const uint8_t BMAC[6] = { 0x02, 0x4D, 0x52, 0x56, 0x03, 0x08 };   /* defaults() */
static const uint8_t PMAC[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t SMAC[6] = { 0x00, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E };   /* DHCP server / router */
static const uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
#define BIP   0xC0A80132u   /* 192.168.1.50 static */
#define PIP   0xC0A8010Au   /* 192.168.1.10 peer   */
#define GWIP  0xC0A80101u   /* 192.168.1.1         */
#define DIP   0xC0A8014Du   /* 192.168.1.77 from DHCP */

/* ------------------------------------------------------------------ byte helpers (independent of the firmware) */
static void p16(uint8_t *b, unsigned o, uint32_t v) { b[o] = (uint8_t)(v >> 8); b[o + 1] = (uint8_t)v; }
static void p32(uint8_t *b, unsigned o, uint32_t v) { p16(b, o, v >> 16); p16(b, o + 2, v); }
static uint16_t g16(const uint8_t *b, unsigned o) { return (uint16_t)((b[o] << 8) | b[o + 1]); }
static uint32_t g32(const uint8_t *b, unsigned o) { return ((uint32_t)g16(b, o) << 16) | g16(b, o + 2); }
static uint32_t sum(const uint8_t *b, unsigned n, uint32_t s)
{
    unsigned i;
    for (i = 0; i + 1 < n; i += 2) s += g16(b, i);
    if (n & 1u) s += (uint32_t)b[n - 1] << 8;
    return s;
}
static uint16_t fold(uint32_t s) { while (s >> 16) s = (s & 0xFFFFu) + (s >> 16); return (uint16_t)s; }
static uint32_t pseudo(uint32_t src, uint32_t dst, unsigned proto, unsigned len)
{
    return (src >> 16) + (src & 0xFFFFu) + (dst >> 16) + (dst & 0xFFFFu) + proto + len;
}

/* ------------------------------------------------------------------ simulation */
static void step(unsigned n) { while (n--) fw_step(); }
static void run_ms(unsigned ms) { while (ms--) { hs_us += 1000u; fw_step(); } }
static uint32_t W(uint32_t a) { return host_win[(a & 0x7FFu) >> 2]; }
static void set_ctl(uint8_t ctl) { win_wr8(W_MAC_LO + 2, ctl); }
static uint32_t cnt(unsigned i) { return W(W_CNT + 4u * i); }

static unsigned seen;
static void boot(uint8_t ctl)
{
    hs_reset(); seen = 0;
    fw_init();
    win_wr(W_STATIC_IP, BIP); win_wr(W_STATIC_MASK, 0xFFFFFF00u); win_wr(W_STATIC_GW, GWIP);
    set_ctl(ctl);
    run_ms(3);
}

/* ------------------------------------------------------------------ peer frame builder */
static uint8_t F[1600];
static unsigned FL;
static uint8_t pad_byte = 0xA5;               /* non-zero Ethernet padding tests the L4 correction */

static void send_frame(void)
{
    while (FL < 60) F[FL++] = pad_byte;
    hs_inject(F, FL);
    step(6);
}
static void eth_hdr(const uint8_t *dst, const uint8_t *src, uint16_t type)
{
    memcpy(F, dst, 6); memcpy(F + 6, src, 6); p16(F, 12, type);
}
/* IPv4 + L4 (already in F + 34, l4len bytes); fills the L4 checksum at ck_off (-1: none) */
static void ip_l4(uint32_t src, uint32_t dst, uint8_t proto, unsigned l4len, int ck_off, int use_pseudo)
{
    uint8_t *ip = F + 14;
    memset(ip, 0, 20);
    ip[0] = 0x45; p16(ip, 2, 20 + l4len); p16(ip, 4, 0x1111); p16(ip, 6, 0x4000); ip[8] = 64; ip[9] = proto;
    p32(ip, 12, src); p32(ip, 16, dst);
    p16(ip, 10, (uint16_t)~fold(sum(ip, 20, 0)));
    if (ck_off >= 0) {
        uint32_t s = use_pseudo ? pseudo(src, dst, proto, l4len) : 0;
        p16(F + 34, (unsigned)ck_off, 0);
        p16(F + 34, (unsigned)ck_off, (uint16_t)~fold(sum(F + 34, l4len, s)));
        if (proto == 17 && g16(F + 34, (unsigned)ck_off) == 0) p16(F + 34, (unsigned)ck_off, 0xFFFF);
    }
    FL = 34 + l4len;
}
static void arp_frame(uint16_t op, const uint8_t *sha, uint32_t spa, const uint8_t *tha, uint32_t tpa, const uint8_t *edst)
{
    eth_hdr(edst, sha, 0x0806);
    p16(F, 14, 1); p16(F, 16, 0x0800); F[18] = 6; F[19] = 4; p16(F, 20, op);
    memcpy(F + 22, sha, 6); p32(F, 28, spa); memcpy(F + 32, tha, 6); p32(F, 38, tpa);
    FL = 42;
    send_frame();
}
static void udp_frame(const uint8_t *smac, const uint8_t *dmac, uint32_t src, uint32_t dst, uint16_t sp, uint16_t dp,
                      const uint8_t *pl, unsigned n, int csum)
{
    uint8_t *u = F + 34;
    eth_hdr(dmac, smac, 0x0800);
    p16(u, 0, sp); p16(u, 2, dp); p16(u, 4, 8 + n); p16(u, 6, 0);
    memcpy(u + 8, pl, n);
    ip_l4(src, dst, 17, 8 + n, csum ? 6 : -1, 1);
    send_frame();
}
static void icmp_frame(uint8_t type, uint16_t id, uint16_t seq, const uint8_t *pl, unsigned n, uint32_t src, int corrupt)
{
    uint8_t *c = F + 34;
    eth_hdr(BMAC, PMAC, 0x0800);
    c[0] = type; c[1] = 0; p16(c, 4, id); p16(c, 6, seq); memcpy(c + 8, pl, n);
    ip_l4(src, my_ip, 1, 8 + n, 2, 0);
    if (corrupt) c[8] ^= 0x01;
    send_frame();
}
static void tcp_frame(uint32_t src, uint16_t sp, uint16_t dp, uint32_t seq, uint32_t ack, uint8_t fl, uint16_t wnd,
                      const uint8_t *pl, unsigned n, int syn_opts)
{
    uint8_t *t = F + 34;
    unsigned hl = syn_opts ? 28 : 20;
    eth_hdr(BMAC, PMAC, 0x0800);
    memset(t, 0, hl);
    p16(t, 0, sp); p16(t, 2, dp); p32(t, 4, seq); p32(t, 8, ack); t[12] = (uint8_t)((hl / 4) << 4); t[13] = fl;
    p16(t, 14, wnd);
    if (syn_opts) { t[20] = 2; t[21] = 4; p16(t, 22, 1460); t[24] = 1; t[25] = 3; t[26] = 3; t[27] = 7; }
    memcpy(t + hl, pl, n);
    ip_l4(src, my_ip, 6, hl + n, 16, 1);
    send_frame();
}

/* ------------------------------------------------------------------ captured-frame checks */
/* seen: captured frames already looked at */
static cap_t *next_cap(void) { return seen < cap_n ? &cap[seen++] : NULL; }
static void skip_caps(void) { seen = cap_n; }
/* returns the L4 header of a valid IPv4 frame of protocol proto, or NULL */
static const uint8_t *ip_ok(const cap_t *c, uint8_t proto, uint32_t *src, uint32_t *dst, unsigned *l4len)
{
    const uint8_t *ip = c->b + 14; unsigned tot; uint32_t s;
    if (c->len < 34 || g16(c->b, 12) != 0x0800 || ip[0] != 0x45 || ip[9] != proto) return NULL;
    if (fold(sum(ip, 20, 0)) != 0xFFFFu) { printf("  bad IP header checksum\n"); return NULL; }
    tot = g16(ip, 2);
    if (14u + tot != c->len) { printf("  IP length %u vs frame %u\n", tot, c->len); return NULL; }
    if ((g16(ip, 6) & 0x4000u) == 0 || ip[8] != 64) { printf("  DF/TTL\n"); return NULL; }
    *src = g32(ip, 12); *dst = g32(ip, 16); *l4len = tot - 20;
    s = proto == 1 ? 0 : pseudo(*src, *dst, proto, *l4len);
    if (!(proto == 17 && g16(ip + 20, 6) == 0) && fold(sum(ip + 20, *l4len, s)) != 0xFFFFu) { printf("  bad L4 checksum\n"); return NULL; }
    return ip + 20;
}

/* ================================================================== tests */
static void t_arp_icmp(void)
{
    cap_t *c; const uint8_t *l4; uint32_t s, d; unsigned n, i;
    uint8_t pl[64];
    boot(1u | 4u);                                              /* enable, static only */
    CHECK(my_ip == BIP, "static IP applied: %08X", my_ip);
    CHECK(hs_local_ip == BIP, "LOCAL_IP register");
    CHECK((W(W_DHCP) >> 24) == D_STATIC && ((W(W_DHCP) >> 16) & 0xFF) == 2, "DHCP window STATIC/src 2: %08X", W(W_DHCP));
    skip_caps();

    arp_frame(1, PMAC, PIP, (const uint8_t *)"\0\0\0\0\0\0", BIP, BCAST);
    c = next_cap();
    CHECK(c && c->len == 42 && !memcmp(c->b, PMAC, 6) && !memcmp(c->b + 6, BMAC, 6) && g16(c->b, 12) == 0x0806, "ARP reply frame");
    if (c) {
        CHECK(g16(c->b, 20) == 2 && !memcmp(c->b + 22, BMAC, 6) && g32(c->b, 28) == BIP, "ARP reply sender");
        CHECK(!memcmp(c->b + 32, PMAC, 6) && g32(c->b, 38) == PIP, "ARP reply target");
    }
    arp_frame(1, PMAC, PIP, (const uint8_t *)"\0\0\0\0\0\0", BIP + 1, BCAST);   /* not for us */
    CHECK(next_cap() == NULL, "no reply to ARP for another IP");

    for (i = 0; i < sizeof pl; i++) pl[i] = (uint8_t)(i * 7 + 1);
    icmp_frame(8, 0x1234, 1, pl, 56, PIP, 0);
    c = next_cap();
    l4 = c ? ip_ok(c, 1, &s, &d, &n) : NULL;
    CHECK(l4 != NULL, "echo reply is valid IPv4/ICMP");
    if (l4) {
        CHECK(!memcmp(c->b, PMAC, 6) && s == BIP && d == PIP, "echo reply addresses");
        CHECK(l4[0] == 0 && l4[1] == 0 && g16(l4, 4) == 0x1234 && g16(l4, 6) == 1 && n == 64, "echo reply header");
        CHECK(!memcmp(l4 + 8, pl, 56), "echo reply payload");
    }
    /* 1-byte payload: frame padded to 60 with 0xA5, odd IP length (pad correction, odd parity) */
    icmp_frame(8, 0x0001, 2, pl, 1, PIP, 0);
    c = next_cap(); l4 = c ? ip_ok(c, 1, &s, &d, &n) : NULL;
    CHECK(l4 && n == 9 && l4[8] == pl[0], "echo reply to a padded odd-length request");
    icmp_frame(8, 0x0001, 3, pl, 2, PIP, 0);                    /* even length, padded */
    c = next_cap(); l4 = c ? ip_ok(c, 1, &s, &d, &n) : NULL;
    CHECK(l4 && n == 10, "echo reply to a padded even-length request");
    icmp_frame(8, 0x0001, 4, pl, 20, PIP, 1);                   /* corrupted */
    CHECK(next_cap() == NULL, "no reply to a bad checksum");
    CHECK(W(W_ICMP_CNT) == 4 && W(W_ICMP_CNT + 4) == 3 && W(W_ICMP_CNT + 16) == 1,
          "ICMP counters rx %u tx %u badsum %u", W(W_ICMP_CNT), W(W_ICMP_CNT + 4), W(W_ICMP_CNT + 16));
    {   /* 1025-byte payload: dropped as oversize */
        static uint8_t big[1100];
        icmp_frame(8, 0x0001, 5, big, 1025, PIP, 0);
        CHECK(next_cap() == NULL && W(W_ICMP_CNT + 12) == 1, "oversize echo dropped and counted");
        icmp_frame(8, 0x0001, 6, big, 1024, PIP, 0);
        c = next_cap(); l4 = c ? ip_ok(c, 1, &s, &d, &n) : NULL;
        CHECK(l4 && n == 1032, "1024-byte echo answered");
    }
    /* UDP to an unregistered port, then a bad UDP checksum */
    {
        uint32_t np = cnt(C_UDP_NOPORT), bc = cnt(C_IP_BAD_CSUM);
        udp_frame(PMAC, BMAC, PIP, BIP, 1234, 4321, pl, 5, 1);
        CHECK(cnt(C_UDP_NOPORT) == np + 1, "UDP no-port counted");
        eth_hdr(BMAC, PMAC, 0x0800);
        memcpy(F + 42, pl, 5); p16(F + 34, 0, 1234); p16(F + 34, 2, 4321); p16(F + 34, 4, 13); p16(F + 34, 6, 0);
        ip_l4(PIP, BIP, 17, 13, 6, 1); F[42] ^= 0x40; send_frame();
        CHECK(cnt(C_IP_BAD_CSUM) == bc + 1, "bad UDP checksum counted");
    }
    /* fast-path peer MAC latch */
    hs_fp_peer = PIP;
    icmp_frame(8, 0x0001, 7, pl, 4, PIP, 0); skip_caps();
    CHECK(hs_fp_hi == (0x80000000u | 0x0011u) && hs_fp_lo == 0x22334455u, "FP_SEEN latched %08X %08X", hs_fp_hi, hs_fp_lo);
    hs_fp_peer = 0;
}

static void t_ring_wrap(void)
{
    unsigned k, replies = 0, before;
    boot(1u | 4u);
    skip_caps();
    for (k = 0; k < 300; k++) {
        if (cap_n > CAP_N - 8) { cap_n = 0; seen = 0; }
        before = cap_n;
        arp_frame(1, PMAC, PIP + (k & 7u), (const uint8_t *)"\0\0\0\0\0\0", BIP, BCAST);
        if (cap_n == before + 1 && g32(cap[before].b, 38) == PIP + (k & 7u)) replies++;
        seen = cap_n;
    }
    CHECK(replies == 300, "300 ARP requests through a wrapping ring: %u replies", replies);
    CHECK(hs_rx_tail == hs_rx_head, "ring drained");
    /* back-to-back: 30 frames queued before the firmware runs (net_poll_rx takes 4 per step) */
    cap_n = 0; seen = 0;
    for (k = 0; k < 30; k++) {
        eth_hdr(BCAST, PMAC, 0x0806);
        p16(F, 14, 1); p16(F, 16, 0x0800); F[18] = 6; F[19] = 4; p16(F, 20, 1);
        memcpy(F + 22, PMAC, 6); p32(F, 28, PIP); memset(F + 32, 0, 6); p32(F, 38, BIP);
        FL = 60; memset(F + 42, 0xA5, 18);
        hs_inject(F, FL);
    }
    step(20);
    CHECK(cap_n == 30 && hs_rx_drops == 0, "30 queued frames answered: %u (drops %u)", cap_n, hs_rx_drops);
}

/* ---- DHCP */
static unsigned bootp(uint8_t *b, uint8_t type, uint32_t xid, uint32_t yi, uint32_t lease)
{
    unsigned o = 240;
    memset(b, 0, 300);
    b[0] = 2; b[1] = 1; b[2] = 6; p32(b, 4, xid); p32(b, 16, yi); memcpy(b + 28, BMAC, 6);
    p32(b, 236, 0x63825363u);
    b[o++] = 53; b[o++] = 1; b[o++] = type;
    b[o++] = 54; b[o++] = 4; p32(b, o, GWIP); o += 4;
    if (type != 6) {
        b[o++] = 1; b[o++] = 4; p32(b, o, 0xFFFFFF00u); o += 4;
        b[o++] = 3; b[o++] = 4; p32(b, o, GWIP); o += 4;
        b[o++] = 6; b[o++] = 4; p32(b, o, 0x08080808u); o += 4;
        b[o++] = 42; b[o++] = 4; p32(b, o, 0xC0A80102u); o += 4;
        b[o++] = 51; b[o++] = 4; p32(b, o, lease); o += 4;
    }
    b[o++] = 255;
    return 300;
}
/* finds DHCP option c in a captured message; returns pointer to its value or NULL */
static const uint8_t *dopt(const uint8_t *m, unsigned n, uint8_t c, unsigned *len)
{
    unsigned o = 240;
    while (o + 1 < n && m[o] != 255) {
        if (m[o] == 0) { o++; continue; }
        if (m[o] == c) { *len = m[o + 1]; return m + o + 2; }
        o += 2u + m[o + 1];
    }
    return NULL;
}
static const uint8_t *dhcp_cap(uint8_t want_type, uint32_t *src, uint32_t *dst, uint32_t *xid)
{
    cap_t *c; const uint8_t *u, *m, *v; unsigned n, l;
    while ((c = next_cap()) != NULL) {
        if (!(u = ip_ok(c, 17, src, dst, &n))) continue;
        if (g16(u, 0) != 68 || g16(u, 2) != 67) continue;
        m = u + 8;
        if (m[0] != 1 || g32(m, 236) != 0x63825363u) return NULL;
        v = dopt(m, n - 8, 53, &l);
        if (!v || *v != want_type) { printf("  DHCP type %u, wanted %u\n", v ? *v : 0, want_type); return NULL; }
        *xid = g32(m, 4);
        return m;
    }
    return NULL;
}

static void t_dhcp(void)
{
    const uint8_t *m, *v; uint32_t s, d, xid; unsigned l; uint8_t b[300];
    boot(1u | 8u);                                             /* enable, link up */
    m = dhcp_cap(1, &s, &d, &xid);
    CHECK(m != NULL, "DISCOVER sent");
    if (!m) return;
    CHECK(s == 0 && d == 0xFFFFFFFFu && !memcmp(cap[seen - 1].b, BCAST, 6), "DISCOVER addressing");
    CHECK(g16(m, 10) == 0x8000 && !memcmp(m + 28, BMAC, 6), "broadcast flag and chaddr");
    v = dopt(m, 300, 12, &l);
    CHECK(v && l == 14 && !memcmp(v, "MRV308_Rebuild", 14), "option 12 host name");
    v = dopt(m, 300, 55, &l);
    CHECK(v && l == 7 && v[0] == 1 && v[3] == 42 && v[6] == 59, "option 55 list");
    v = dopt(m, 300, 61, &l);
    CHECK(v && l == 7 && v[0] == 1 && !memcmp(v + 1, BMAC, 6), "option 61 client id");
    CHECK((W(W_DHCP) >> 24) == D_SELECTING && W(W_DHCP_CNT) == 1, "SELECTING, DISCOVER_TX 1");

    udp_frame(SMAC, BCAST, GWIP, 0xFFFFFFFFu, 67, 68, b, bootp(b, 2, xid + 1, DIP, 60), 1);   /* wrong xid */
    CHECK(W(W_DHCP_CNT + 20) == 1 && (W(W_DHCP) >> 24) == D_SELECTING, "wrong xid counted as BAD_RX");
    udp_frame(SMAC, BCAST, GWIP, 0xFFFFFFFFu, 67, 68, b, bootp(b, 2, xid, DIP, 60), 1);
    m = dhcp_cap(3, &s, &d, &xid);
    CHECK(m != NULL, "REQUEST after OFFER");
    if (!m) return;
    v = dopt(m, 300, 50, &l); CHECK(v && l == 4 && g32(v, 0) == DIP, "option 50 requested IP");
    v = dopt(m, 300, 54, &l); CHECK(v && l == 4 && g32(v, 0) == GWIP, "option 54 server");
    CHECK(s == 0 && d == 0xFFFFFFFFu, "REQUEST broadcast from 0.0.0.0");
    hs_events = 0;
    udp_frame(SMAC, BCAST, GWIP, 0xFFFFFFFFu, 67, 68, b, bootp(b, 5, xid, DIP, 60), 1);
    CHECK(my_ip == DIP && hs_local_ip == DIP, "bound to %08X", my_ip);
    CHECK((W(W_DHCP) >> 24) == D_BOUND && ((W(W_DHCP) >> 16) & 0xFF) == 1, "BOUND, source DHCP");
    CHECK(W(W_DHCP + 8) == 0xFFFFFF00u && W(W_DHCP + 12) == GWIP && W(W_DHCP + 16) == 0x08080808u &&
          W(W_DHCP + 20) == 0xC0A80102u && W(W_DHCP + 28) == 60, "lease details in the window");
    CHECK(hs_events & EV_DHCP, "DHCP event raised");

    /* renew at T1 = 30 s: unicast to the server, which needs ARP first */
    run_ms(29000); skip_caps();
    run_ms(1500);
    CHECK((W(W_DHCP) >> 24) == D_RENEWING, "RENEWING at T1 (state %u)", W(W_DHCP) >> 24);
    {
        cap_t *c = next_cap();
        CHECK(c && g16(c->b, 12) == 0x0806 && g16(c->b, 20) == 1 && g32(c->b, 38) == GWIP && g32(c->b, 28) == DIP, "ARP request for the server");
    }
    arp_frame(2, SMAC, GWIP, BMAC, DIP, BMAC);
    run_ms(1100);
    m = dhcp_cap(3, &s, &d, &xid);
    CHECK(m && s == DIP && d == GWIP && g32(m, 12) == DIP && !memcmp(cap[seen - 1].b, SMAC, 6), "unicast renew REQUEST with ciaddr");
    if (!m) return;
    CHECK(dopt(m, 300, 50, &l) == NULL && dopt(m, 300, 54, &l) == NULL, "renew REQUEST without options 50/54");
    udp_frame(SMAC, BMAC, GWIP, DIP, 67, 68, b, bootp(b, 5, xid, DIP, 60), 1);
    CHECK((W(W_DHCP) >> 24) == D_BOUND && my_ip == DIP, "BOUND again after renew ACK");
    CHECK(W(W_DHCP_CNT + 12) == 2, "ACK_RX 2");

    /* no answer to the next renew: REBINDING at T2 (52 s), then the address goes at expiry */
    run_ms(53000); skip_caps();
    CHECK((W(W_DHCP) >> 24) == D_REBINDING, "REBINDING at T2 (state %u)", W(W_DHCP) >> 24);
    run_ms(8000);
    CHECK(my_ip == 0 && ((W(W_DHCP) >> 24) == D_INIT || (W(W_DHCP) >> 24) == D_SELECTING), "lease expired: address dropped");

    /* NAK while requesting */
    boot(1u | 8u);
    m = dhcp_cap(1, &s, &d, &xid);
    udp_frame(SMAC, BCAST, GWIP, 0xFFFFFFFFu, 67, 68, b, bootp(b, 2, xid, DIP, 60), 1);
    m = dhcp_cap(3, &s, &d, &xid);
    udp_frame(SMAC, BCAST, GWIP, 0xFFFFFFFFu, 67, 68, b, bootp(b, 6, xid, 0, 0), 1);
    CHECK((W(W_DHCP) >> 24) == D_INIT && my_ip == 0 && W(W_DHCP_CNT + 16) == 1, "NAK -> INIT (state %u ip %08X nak %u)", W(W_DHCP) >> 24, my_ip, W(W_DHCP_CNT + 16));
    run_ms(1100);
    CHECK(dhcp_cap(1, &s, &d, &xid) != NULL, "DISCOVER again after NAK");
}

static void t_dhcp_fallback(void)
{
    uint32_t s, d, xid; unsigned discovers = 0;
    boot(1u | 2u | 8u);                                        /* enable, fallback, link */
    run_ms(191000);
    CHECK(my_ip == 0, "no address before 192 s");
    run_ms(2000);
    CHECK(my_ip == BIP && ((W(W_DHCP) >> 16) & 0xFF) == 2, "static fallback after 192 s (src %u)", (W(W_DHCP) >> 16) & 0xFF);
    while (dhcp_cap(1, &s, &d, &xid)) discovers++;
    CHECK(discovers >= 5 && discovers <= 8, "DISCOVER backoff 4..64 s: %u sent in 193 s", discovers);
    skip_caps();
    run_ms(70000);
    CHECK(dhcp_cap(1, &s, &d, &xid) != NULL && my_ip == BIP, "DHCP keeps trying during the fallback");
}

/* ---- TCP */
static const uint8_t *tcp_cap(uint32_t *seq, uint32_t *ack, uint8_t *fl, unsigned *dlen, uint16_t *dp)
{
    cap_t *c = next_cap(); const uint8_t *t; uint32_t s, d; unsigned n;
    if (!c || !(t = ip_ok(c, 6, &s, &d, &n))) return NULL;
    *seq = g32(t, 4); *ack = g32(t, 8); *fl = t[13]; *dlen = n - (t[12] >> 4) * 4u; *dp = g16(t, 2);
    return t;
}
#define SLOT_ST(n) (W(W_SLOT(n)) >> 24)
#define SLOT_FL(n) ((W(W_SLOT(n)) >> 16) & 0xFF)

static void t_tcp_http(void)
{
    const uint8_t *t; uint32_t seq, ack, iss, pseq = 1000; uint8_t fl; unsigned dlen, i; uint16_t dp;
    static const char req[] = "GET / HTTP/1.0\r\n\r\n";
    static uint8_t resp[700];
    boot(1u | 4u);
    win_wr(W_TCP_LISTEN, 0x03000000u);                         /* LISTEN_EN b0 HTTP, b1 iperf (byte 0x504) */
    skip_caps();
    tcp_frame(PIP, 40000, 80, pseq, 0, 0x02, 64240, NULL, 0, 1);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && fl == 0x12 && ack == pseq + 1 && dp == 40000, "SYN-ACK");
    if (!t) return;
    CHECK((t[12] >> 4) == 6 && t[20] == 2 && g16(t, 22) == 536, "SYN-ACK MSS 536, no WS on an HTTP slot");
    iss = seq; pseq++;
    CHECK(SLOT_ST(0) == T_SYN_RCVD, "slot 0 SYN_RCVD");
    tcp_frame(PIP, 40000, 80, pseq, iss + 1, 0x10, 64240, NULL, 0, 0);
    CHECK(SLOT_ST(0) == T_ESTABLISHED && (SLOT_FL(0) & TF_CONN), "ESTABLISHED, CONN flag");
    CHECK((W(W_SLOT(0) + 4) & 1u) == 1u, "TX_FREE enabled");
    CHECK(hs_events & 1u, "TCP attention level");

    tcp_frame(PIP, 40000, 80, pseq, iss + 1, 0x18, 64240, (const uint8_t *)req, sizeof req - 1, 0);
    CHECK(hs_ptr[0][P_RX_WR] == sizeof req - 1 && !memcmp(host_ring[0], req, sizeof req - 1), "request in slot 0 RX ring");
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && fl == 0x10 && ack == pseq + sizeof req - 1 && dlen == 0, "ACK of the request");
    CHECK(t && g16(t, 14) == 512 - (sizeof req - 1), "advertised window = ring free %u", t ? g16(t, 14) : 0);
    pseq += sizeof req - 1;
    hs_ptr[0][P_RX_RD] = hs_ptr[0][P_RX_WR];                    /* GD32 popped it */

    /* GD32 pushes 700 B (as two pushes: the ring holds 512), commits, closes */
    for (i = 0; i < sizeof resp; i++) resp[i] = (uint8_t)('A' + i % 26);
    for (i = 0; i < 500; i++) host_ring[0][512 + i] = resp[i];
    hs_ptr[0][P_TX_WR] = 500; hs_ptr[0][P_TX_CM] = 500; hs_cmd(Q_TX_COMMIT, 0);
    step(3);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && seq == iss + 1 && dlen == 500 && (fl & 0x08) && !memcmp(t + 20, resp, 500), "500 B segment from the TX ring");
    tcp_frame(PIP, 40000, 80, pseq, iss + 1 + 500, 0x10, 64240, NULL, 0, 0);
    CHECK(hs_ptr[0][P_TX_UNA] == 500, "TX_UNA moved to 500 (%u)", hs_ptr[0][P_TX_UNA]);
    for (i = 500; i < 700; i++) host_ring[0][512 + (i & 511)] = resp[i];
    hs_ptr[0][P_TX_WR] = 700 & 1023; hs_cmd(Q_TCP_CMD, (0u << 3) | TC_CLOSE);   /* CLOSE latches TX_CM */
    step(4);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && seq == iss + 501 && dlen == 200 && !memcmp(t + 20, resp + 500, 200), "200 B across the ring end");
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && (fl & 0x01) && seq == iss + 701 && dlen == 0, "FIN after the data");
    CHECK(SLOT_ST(0) == T_FIN_WAIT_1, "FIN_WAIT_1");
    tcp_frame(PIP, 40000, 80, pseq, iss + 702, 0x11, 64240, NULL, 0, 0);    /* ACK of all + peer FIN */
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && fl == 0x10 && ack == pseq + 1, "ACK of the peer FIN");
    CHECK(SLOT_ST(0) == T_TIME_WAIT, "TIME_WAIT (state %u)", SLOT_ST(0));
    run_ms(2100);
    CHECK(SLOT_ST(0) == T_CLOSED && (SLOT_FL(0) & TF_CLOSED) && (SLOT_FL(0) & TF_FIN), "CLOSED with FIN|CLOSED flags");
    hs_cmd(Q_TCP_CMD, (0u << 3) | TC_ACK_EVENT); step(2);
    CHECK(SLOT_FL(0) == 0 && !(hs_events & 1u), "ACK_EVENT clears the flags");

    /* retransmission: data not acknowledged is resent after the RTO (200 ms) */
    skip_caps(); pseq = 5000;
    tcp_frame(PIP, 40001, 80, pseq, 0, 0x02, 64240, NULL, 0, 1);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp); iss = seq; pseq++;
    tcp_frame(PIP, 40001, 80, pseq, iss + 1, 0x10, 64240, NULL, 0, 0);
    for (i = 0; i < 100; i++) host_ring[0][512 + i] = (uint8_t)i;
    hs_ptr[0][P_TX_WR] = 100; hs_ptr[0][P_TX_CM] = 100; hs_cmd(Q_TX_COMMIT, 0); step(3);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && dlen == 100, "segment sent");
    run_ms(150); CHECK(next_cap() == NULL, "nothing before the RTO");
    run_ms(100);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && dlen == 100 && seq == iss + 1, "retransmitted after the RTO");
    CHECK(cnt(C_TCP_RETX) == 1, "TCP_RETX 1");
    tcp_frame(PIP, 40001, 80, pseq, iss + 101, 0x14, 0, NULL, 0, 0);          /* RST */
    CHECK(SLOT_ST(0) == T_CLOSED && (SLOT_FL(0) & TF_RST), "RST closes the slot with RST flag");
}

static void t_tcp_busy_rst(void)
{
    const uint8_t *t; uint32_t seq, ack, ck; uint8_t fl; unsigned dlen, i; uint16_t dp;
    boot(1u | 4u);
    win_wr(W_TCP_LISTEN, 0x01000000u);
    skip_caps();
    for (i = 0; i < 6; i++) tcp_frame(PIP, (uint16_t)(41000 + i), 80, 100 * i, 0, 0x02, 64240, NULL, 0, 1);
    for (i = 0; i < 6; i++) CHECK(SLOT_ST(i) == T_SYN_RCVD, "slot %u taken", i);
    skip_caps();
    tcp_frame(PIP, 42000, 80, 7000, 0, 0x02, 64240, NULL, 0, 1);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && fl == 0x12 && ack == 7001, "busy SYN-ACK");
    CHECK(cnt(C_TCP_BUSY) == 1, "TCP_BUSY 1");
    ck = seq;
    tcp_frame(PIP, 42000, 80, 7001, ck + 1, 0x18, 64240, (const uint8_t *)"GET /", 5, 0);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && dlen == BUSY503_LEN && (fl & 0x01) && seq == ck + 1 && ack == 7006, "busy page with FIN");
    if (t) CHECK(!memcmp(t + 20, busy503, BUSY503_LEN) && !memcmp(t + 20, "HTTP/1.", 7), "busy page content");
    tcp_frame(PIP, 42000, 80, 7006, ck + BUSY503_LEN + 2, 0x11, 64240, NULL, 0, 0);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && fl == 0x10 && ack == 7007, "ACK of the peer FIN in the busy exchange");
    for (i = 0; i < 6; i++) CHECK(SLOT_ST(i) == T_SYN_RCVD, "slot %u untouched", i);

    /* closed port: RST|ACK */
    tcp_frame(PIP, 43000, 81, 9000, 0, 0x02, 64240, NULL, 0, 1);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && fl == 0x14 && seq == 0 && ack == 9001, "RST|ACK to a closed port");
    /* half-open SYN_RCVD slots are freed after the retries */
    run_ms(200u * 127u + 2000u);
    for (i = 0; i < 6; i++) CHECK(SLOT_ST(i) == T_CLOSED && SLOT_FL(i) == 0, "half-open slot %u freed quietly", i);
}

static void t_tcp_iperf(void)
{
    const uint8_t *t; uint32_t seq, ack, iss6; uint8_t fl; unsigned dlen; uint16_t dp;
    boot(1u | 4u);
    win_wr(W_TCP_LISTEN, 0x02000000u);                         /* iperf only */
    skip_caps();
    tcp_frame(PIP, 50000, 5201, 1, 0, 0x02, 64240, NULL, 0, 1);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp); iss6 = seq;
    CHECK(t && SLOT_ST(6) == T_SYN_RCVD && (t[12] >> 4) == 6, "control on slot 6, no WS");
    tcp_frame(PIP, 50000, 5201, 2, iss6 + 1, 0x10, 64240, NULL, 0, 0);
    win_wr(W_TCP_LISTEN, 0x06000000u);                         /* DATA_EXPECT */
    tcp_frame(PIP, 50001, 5201, 1, 0, 0x02, 64240, NULL, 0, 1);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && SLOT_ST(7) == T_SYN_RCVD, "data connection on slot 7");
    CHECK(t && (t[12] >> 4) == 7 && g16(t, 22) == 1460 && t[24] == 1 && t[25] == 3 && t[27] == 7, "slot 7 MSS 1460, WS 7");
    tcp_frame(PIP, 50001, 5201, 2, seq + 1, 0x10, 1000, NULL, 0, 0);
    CHECK(SLOT_ST(7) == T_ESTABLISHED, "slot 7 ESTABLISHED");
    hs_cmd(Q_TCP_CMD, (7u << 3) | TC_SELECT); step(2);
    CHECK((W(W_TCP_WIN) >> 24) == 7 && W(W_TCP_WIN + 4) == PIP && W(W_TCP_WIN + 8) == ((50001u << 16) | 5201u) &&
          W(W_TCP_WIN + 20) == 2 && (W(W_TCP_WIN) & 0xFF) == 7, "SELECT detail window");
    hs_cmd(Q_TCP_CMD, (7u << 3) | TC_FP_HANDOFF); step(2);
    CHECK(SLOT_ST(7) == T_FASTPATH, "FP_HANDOFF -> FASTPATH");
    skip_caps();
    tcp_frame(PIP, 50001, 5201, 2, seq + 1, 0x11, 1000, NULL, 0, 0);
    CHECK(next_cap() == NULL && SLOT_ST(7) == T_FASTPATH, "segments ignored in FASTPATH");
    win_wr(W_TCP_FP_SND, 0x12345678u); win_wr(W_TCP_FP_RCV, 0x00ABCDEFu);
    hs_cmd(Q_TCP_CMD, (7u << 3) | TC_FP_RESUME); step(2);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(SLOT_ST(7) == T_ESTABLISHED && t && fl == 0x10 && seq == 0x12345678u && ack == 0x00ABCDEFu, "FP_RESUME sends an ACK with the new numbers");
}

static void t_tcp_connect(void)
{
    const uint8_t *t; uint32_t seq, ack; uint8_t fl; unsigned dlen; uint16_t dp;
    boot(1u | 4u);
    skip_caps();
    win_wr(W_TCP_CMD_IP, PIP); win_wr(W_TCP_CMD_PORTS, (8080u << 16) | 30000u);
    hs_cmd(Q_TCP_CMD, (2u << 3) | TC_CONNECT); step(3);
    { cap_t *c = next_cap(); CHECK(c && g16(c->b, 12) == 0x0806 && g32(c->b, 38) == PIP, "ARP before CONNECT"); }
    arp_frame(2, PMAC, PIP, BMAC, BIP, BMAC);
    run_ms(260);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && fl == 0x02 && dp == 8080 && SLOT_ST(2) == T_SYN_SENT, "SYN after ARP (retry timer)");
    if (!t) return;
    tcp_frame(PIP, 8080, 30000, 777, seq + 1, 0x12, 8192, NULL, 0, 1);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(SLOT_ST(2) == T_ESTABLISHED && t && fl == 0x10 && ack == 778, "active open ESTABLISHED");
    hs_cmd(Q_TCP_CMD, (2u << 3) | TC_ABORT); step(2);
    t = tcp_cap(&seq, &ack, &fl, &dlen, &dp);
    CHECK(t && (fl & 0x04) && SLOT_ST(2) == T_CLOSED && (SLOT_FL(2) & TF_TIMEOUT), "ABORT sends RST");
}

/* ---- ping client */
static void t_ping(void)
{
    cap_t *c; const uint8_t *l4; uint32_t s, d; unsigned n;
    boot(1u | 4u);
    skip_caps();
    win_wr(W_PING, PIP); win_wr(W_PING + 4, (0x4D52u << 16) | 56u);
    win_wr(W_PING + 8, (3u << 16) | 100u); win_wr(W_PING + 12, 500000u);
    hs_cmd(Q_PING_GO, 0); step(2);
    run_ms(2);
    c = next_cap();
    CHECK(c && g16(c->b, 12) == 0x0806 && g32(c->b, 38) == PIP, "ARP for the ping target");
    arp_frame(2, PMAC, PIP, BMAC, BIP, BMAC);
    run_ms(2);
    c = next_cap(); l4 = c ? ip_ok(c, 1, &s, &d, &n) : NULL;
    CHECK(l4 && l4[0] == 8 && g16(l4, 4) == 0x4D52 && g16(l4, 6) == 0 && n == 64 && d == PIP, "echo request 0");
    hs_us += 1234; icmp_frame(0, 0x4D52, 0, l4 ? l4 + 8 : F, 56, PIP, 0);
    CHECK((W(W_PING_RES) >> 24) == 1 && (W(W_PING_RES) & 0xFFFF) == 0 && W(W_PING_RES + 4) >= 1234 && W(W_PING_RES + 4) <= 2234,
          "result 0: rtt %u", W(W_PING_RES + 4));
    icmp_frame(0, 0x4D52, 0, l4 ? l4 + 8 : F, 56, PIP, 0);
    CHECK((W(W_PING_LD) & 0xFFFF) == 1, "duplicate counted");
    run_ms(100);
    c = next_cap(); l4 = c ? ip_ok(c, 1, &s, &d, &n) : NULL;
    CHECK(l4 && g16(l4, 6) == 1, "echo request 1 after 100 ms");
    run_ms(100);
    c = next_cap(); l4 = c ? ip_ok(c, 1, &s, &d, &n) : NULL;
    CHECK(l4 && g16(l4, 6) == 2, "echo request 2");
    icmp_frame(0, 0x4D52, 2, l4 ? l4 + 8 : F, 56, PIP, 0);
    hs_events = 0;
    run_ms(600);                                                /* seq 1 times out */
    CHECK((W(W_PING_SR) >> 16) == 3 && (W(W_PING_SR) & 0xFFFF) == 2, "sent 3 received 2: %08X", W(W_PING_SR));
    CHECK((W(W_PING_RES) >> 24) == 3, "3 results queued");
    CHECK(((W(W_PING_BUSY) >> 8) & 1u) == 0 && (hs_events & EV_PING), "ping done, event");
    hs_cmd(Q_PING_POP, 0); step(2);
    CHECK((W(W_PING_RES) >> 24) == 2 && (W(W_PING_RES) & 0xFFFF) == 2, "after POP: result seq 2 (%08X)", W(W_PING_RES));
    hs_cmd(Q_PING_POP, 0); step(2);
    CHECK((W(W_PING_RES) >> 24) == 1 && (W(W_PING_RES) & 0xFFFF) == 1 && W(W_PING_RES + 4) == 0xFFFFFFFFu, "lost seq 1 reported");
}

/* ---- mailbox */
static void t_mailbox(void)
{
    cap_t *c; const uint8_t *u; uint32_t s, d; unsigned n, i;
    static const char msg[] = "hello mailbox";
    boot(1u | 4u);
    win_wr(W_MBX_PORTS, 5000u << 16);
    skip_caps();
    udp_frame(PMAC, BMAC, PIP, BIP, 6000, 5000, (const uint8_t *)msg, 13, 1);
    CHECK(W(W_MBX_RX) == ((1u << 24) | 13u) && W(W_MBX_RX + 4) == PIP && W(W_MBX_RX + 8) == ((6000u << 16) | 5000u), "RX header");
    CHECK(!memcmp(host_mbx, msg, 13), "RX payload in the mailbox RAM");
    CHECK(hs_events & 2u, "mailbox level event");
    udp_frame(PMAC, BMAC, PIP, BIP, 6000, 5000, (const uint8_t *)msg, 13, 1);
    CHECK(W(W_MBX_DROP) == 1, "second datagram dropped while full");
    hs_cmd(Q_MBX_DONE, 0); step(2);
    CHECK(W(W_MBX_RX) == 0 && !(hs_events & 2u), "RX_DONE frees the mailbox");
    udp_frame(PMAC, BMAC, PIP, BIP, 6000, 5000, (const uint8_t *)msg, 0, 1);
    CHECK(W(W_MBX_RX) == (1u << 24), "empty datagram accepted");
    hs_cmd(Q_MBX_DONE, 0); step(2);

    for (i = 0; i < 21; i++) host_mbx[512 + i] = (uint8_t)(0x30 + i);
    hs_mbx_tx_wr = 21;
    win_wr(W_MBX_TX_IP, PIP); win_wr(W_MBX_TX_PORTS, (6000u << 16) | 5000u);
    hs_cmd(Q_MBX_GO, 0); step(2);
    c = next_cap();
    CHECK(c && g16(c->b, 12) == 0x0806 && g32(c->b, 38) == PIP, "ARP for the mailbox peer (RX does not fill the ARP cache)");
    arp_frame(2, PMAC, PIP, BMAC, BIP, BMAC);
    run_ms(2);
    c = next_cap();
    u = c ? ip_ok(c, 17, &s, &d, &n) : NULL;
    CHECK(u && g16(u, 0) == 5000 && g16(u, 2) == 6000 && n == 29 && d == PIP && !memcmp(c->b, PMAC, 6),
          "TX datagram 5000 -> 6000, 21 B");
    CHECK(u && g16(u, 6) != 0 && !memcmp(u + 8, host_mbx + 512, 21), "TX checksum present, payload");
    CHECK(hs_mbx_tx_wr == 0 && W(W_MBX_TX) == 0, "TX pointer cleared, not busy");

    /* unresolved peer: dropped after 1.5 s */
    win_wr(W_MBX_TX_IP, PIP + 5); hs_mbx_tx_wr = 4;
    hs_cmd(Q_MBX_GO, 0); step(2);
    CHECK(((W(W_MBX_TX) >> 16) & 1u) == 1u, "TX busy while resolving");
    run_ms(1600);
    CHECK(W(W_MBX_TX) == 0 && W(W_MBX_BAD) == 1, "unresolved TX dropped and counted");
}

static void t_net_ctrl(void)
{
    boot(1u | 4u);
    CHECK(my_ip == BIP, "on");
    set_ctl(0); run_ms(2);
    CHECK(my_ip == 0 && hs_local_ip == 0, "NET_CTRL b0 = 0 resets the stack");
    skip_caps();
    arp_frame(1, PMAC, PIP, (const uint8_t *)"\0\0\0\0\0\0", BIP, BCAST);
    CHECK(next_cap() == NULL && hs_rx_tail == hs_rx_head, "frames discarded while off");
    set_ctl(1u | 4u); run_ms(3);
    arp_frame(1, PMAC, PIP, (const uint8_t *)"\0\0\0\0\0\0", BIP, BCAST);
    CHECK(next_cap() != NULL, "answers again after re-enable");
}

/* ------------------------------------------------------------------ NET-04: malformed input
 * Every class of malformed frame is dropped and counted; then a seeded random campaign of
 * mutated and truncated frames must leave the board answering ARP, ping and HTTP SYNs, and
 * every frame the firmware sends meanwhile must be a well-formed ARP or IPv4 frame. */
static uint32_t rng = 0x2026C0DEu;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

/* a frame the firmware sent: ARP reply/request, or IPv4 with valid header and L4 checksums */
static int tx_well_formed(const cap_t *c)
{
    uint32_t s, d; unsigned n;
    if (c->len >= 42 && g16(c->b, 12) == 0x0806) return g16(c->b, 14) == 1 && g16(c->b, 16) == 0x0800;
    if (c->len < 34 || g16(c->b, 12) != 0x0800) return 0;
    return ip_ok(c, c->b[23], &s, &d, &n) != NULL;
}
static unsigned bad_tx, all_tx;
static void check_new_tx(void)
{
    cap_t *c;
    while ((c = next_cap()) != NULL)
        if (all_tx++, !tx_well_formed(c)) { bad_tx++; if (bad_tx < 4) printf("  malformed TX frame, %u bytes, type %04X\n", c->len, g16(c->b, 12)); }
    if (cap_n > CAP_N - 16) { cap_n = 0; seen = 0; }
}

static void t_fuzz(void)
{
    static uint8_t tmpl[4][200]; static unsigned tl[4];
    uint8_t pl[64]; unsigned i, k, hdr0, ck0, other0, tcpbad0, n;
    cap_t *c; const uint8_t *l4; uint32_t s, d;
    boot(1u | 4u);
    win_wr(W_TCP_LISTEN, 0x01000000u);
    skip_caps();
    for (i = 0; i < sizeof pl; i++) pl[i] = (uint8_t)(i ^ 0x5A);

    /* ---- classes, one each */
    hdr0 = cnt(C_IP_BAD_HDR); ck0 = cnt(C_IP_BAD_CSUM); other0 = cnt(C_IP_OTHER); tcpbad0 = cnt(C_TCP_BAD);
    for (n = 1; n < 14; n++) { memset(F, 0xFF, n); hs_inject(F, n); step(3); }          /* runts */
    CHECK(cap_n == seen, "runt frames: no reply");
    icmp_frame(8, 1, 1, pl, 8, PIP, 0); skip_caps();                                   /* baseline */
    eth_hdr(BMAC, PMAC, 0x0800); memset(F + 34, 0, 8); ip_l4(PIP, BIP, 1, 8, 2, 0);
    F[14] = 0x65; send_frame();                                                         /* version 6 */
    eth_hdr(BMAC, PMAC, 0x0800); ip_l4(PIP, BIP, 1, 8, 2, 0);
    F[14] = 0x44; p16(F, 24, 0); p16(F, 24, (uint16_t)~fold(sum(F + 14, 16, 0))); send_frame();   /* IHL 4 */
    eth_hdr(BMAC, PMAC, 0x0800); memset(F + 34, 0, 8); ip_l4(PIP, BIP, 1, 8, 2, 0);
    p16(F, 16, 400); p16(F, 24, 0); p16(F, 24, (uint16_t)~fold(sum(F + 14, 20, 0))); send_frame();  /* length > frame */
    eth_hdr(BMAC, PMAC, 0x0800); memset(F + 34, 0, 8); ip_l4(PIP, BIP, 1, 8, 2, 0);
    p16(F, 20, 0x2000); p16(F, 24, 0); p16(F, 24, (uint16_t)~fold(sum(F + 14, 20, 0))); send_frame(); /* fragment */
    eth_hdr(BMAC, PMAC, 0x0800); memset(F + 34, 0, 8); ip_l4(PIP, BIP, 1, 8, 2, 0);
    F[24] ^= 0x10; send_frame();                                                        /* IP header checksum */
    CHECK(cnt(C_IP_BAD_HDR) == hdr0 + 4, "bad version / IHL / length / fragment counted (%u)", cnt(C_IP_BAD_HDR) - hdr0);
    CHECK(cnt(C_IP_BAD_CSUM) == ck0 + 1, "bad IP header checksum counted");
    hdr0 = cnt(C_IP_BAD_HDR);
    eth_hdr(BMAC, PMAC, 0x0800); p16(F + 34, 0, 1); p16(F + 34, 2, 2); p16(F + 34, 4, 30); p16(F + 34, 6, 0);
    memcpy(F + 42, pl, 4); ip_l4(PIP, BIP, 17, 12, -1, 1); send_frame();               /* UDP length != IP */
    CHECK(cnt(C_IP_BAD_HDR) == hdr0 + 1, "UDP length mismatch counted");
    eth_hdr(BMAC, PMAC, 0x0800); memcpy(F + 34, pl, 8); ip_l4(PIP, BIP, 47, 8, -1, 0); send_frame();   /* GRE */
    CHECK(cnt(C_IP_OTHER) == other0 + 1, "unknown protocol counted");
    eth_hdr(BMAC, PMAC, 0x0800); memset(F + 34, 0, 4); F[34] = 8; ip_l4(PIP, BIP, 1, 4, -1, 0); send_frame();  /* ICMP < 8 B */
    eth_hdr(BMAC, PMAC, 0x0800); memset(F + 34, 0, 20); p16(F + 34, 0, 44001); p16(F + 34, 2, 80);
    F[34 + 12] = 0xF0; F[34 + 13] = 0x02; ip_l4(PIP, BIP, 6, 20, 16, 1); send_frame();  /* doff 60 > segment */
    eth_hdr(BMAC, PMAC, 0x0800); memset(F + 34, 0, 20); p16(F + 34, 0, 44002); p16(F + 34, 2, 80);
    F[34 + 12] = 0x40; F[34 + 13] = 0x02; ip_l4(PIP, BIP, 6, 20, 16, 1); send_frame();  /* doff 16 < 20 */
    eth_hdr(BMAC, PMAC, 0x0800); memset(F + 34, 0, 20); p16(F + 34, 0, 44004); p16(F + 34, 2, 80);
    F[34 + 12] = 0x50; F[34 + 13] = 0x02; ip_l4(PIP, BIP, 6, 20, 16, 1); F[34 + 16] ^= 0x22; send_frame();  /* TCP checksum */
    CHECK(cnt(C_TCP_BAD) == tcpbad0 + 3, "bad TCP offset x2 and checksum counted (%u)", cnt(C_TCP_BAD) - tcpbad0);
    skip_caps();

    /* ---- templates for the random campaign */
    arp_frame(1, PMAC, PIP, (const uint8_t *)"\0\0\0\0\0\0", BIP, BCAST); memcpy(tmpl[0], F, FL); tl[0] = FL;
    icmp_frame(8, 7, 7, pl, 40, PIP, 0);                                  memcpy(tmpl[1], F, FL); tl[1] = FL;
    udp_frame(PMAC, BMAC, PIP, BIP, 5000, 68, pl, 30, 1);                 memcpy(tmpl[2], F, FL); tl[2] = FL;
    tcp_frame(PIP, 45000, 80, 77, 0, 0x02, 64240, NULL, 0, 1);            memcpy(tmpl[3], F, FL); tl[3] = FL;
    skip_caps();
    bad_tx = 0; all_tx = 0;
    for (k = 0; k < 3000; k++) {
        unsigned t = rnd() & 3u, len = tl[t], m;
        if ((rnd() & 15u) == 0) {                                          /* raw garbage, any length */
            len = 14 + rnd() % 1500u;
            for (i = 0; i < len; i++) F[i] = (uint8_t)rnd();
            if (rnd() & 1u) memcpy(F, BMAC, 6);
            if (rnd() & 1u) p16(F, 12, (rnd() & 1u) ? 0x0800 : 0x0806);
        } else {
            memcpy(F, tmpl[t], len);
            for (m = 1 + rnd() % 4u; m; m--) F[14 + rnd() % (len - 14)] ^= (uint8_t)(1u << (rnd() & 7u));
            if ((rnd() & 3u) == 0) len = 14 + rnd() % (len - 13);         /* truncate */
            if ((rnd() & 7u) == 0) p16(F, 16, rnd() & 0x7FFu);             /* IP length anywhere */
        }
        FL = len; send_frame();
        if ((k & 63u) == 0) run_ms(1);
        check_new_tx();
    }
    run_ms(10); check_new_tx();
    CHECK(bad_tx == 0, "every frame sent during 3000 malformed inputs is well formed (%u bad of %u)", bad_tx, all_tx);
    CHECK(all_tx >= 100, "the campaign made the firmware answer (%u frames sent)", all_tx);

    /* ---- the board still works: ARP, ping, a new HTTP connection */
    run_ms(200u * 127u + 2000u);                                           /* half-open slots expire */
    skip_caps();
    arp_frame(1, PMAC, PIP, (const uint8_t *)"\0\0\0\0\0\0", BIP, BCAST);
    c = next_cap();
    CHECK(c && c->len == 42 && g16(c->b, 20) == 2, "ARP still answered after the fuzz campaign");
    icmp_frame(8, 0x4242, 9, pl, 32, PIP, 0);
    c = next_cap(); l4 = c ? ip_ok(c, 1, &s, &d, &n) : NULL;
    CHECK(l4 && l4[0] == 0 && g16(l4, 4) == 0x4242 && !memcmp(l4 + 8, pl, 32), "ping still answered after the fuzz campaign");
    tcp_frame(PIP, 46000, 80, 500, 0, 0x02, 64240, NULL, 0, 1);
    {
        uint32_t sq, ak; uint8_t fl; unsigned dl; uint16_t dp;
        l4 = tcp_cap(&sq, &ak, &fl, &dl, &dp);
        CHECK(l4 && fl == 0x12 && ak == 501, "new HTTP connection accepted after the fuzz campaign");
    }
}

int main(void)
{
    t_arp_icmp();
    t_ring_wrap();
    t_dhcp();
    t_dhcp_fallback();
    t_tcp_http();
    t_tcp_busy_rst();
    t_tcp_iperf();
    t_tcp_connect();
    t_ping();
    t_mailbox();
    t_net_ctrl();
    t_fuzz();
    printf("%u checks, %u failed -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
