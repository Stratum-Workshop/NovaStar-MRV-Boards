/* MRV308_Rebuild soft-CPU firmware: DHCP client. Same behaviour as rtl/dhcp_client.v:
 *   option 12 host name, option 55 asks 1,3,6,42,51,58,59; renew at T1 (unicast), rebind at
 *   T2 (broadcast), address dropped at expiry; backoff 4..64 s + 0..1023 ms jitter; NAK in every
 *   requesting state; INIT-REBOOT when the link returns with a valid lease; static fallback
 *   after 192 s without a lease (addr_source 2, DHCP keeps trying); static-only mode. */
#include "dhcp.h"
#include "fw.h"

#define D_CNT_DISCOVER (W_DHCP_CNT + 0)
#define D_CNT_OFFER    (W_DHCP_CNT + 4)
#define D_CNT_REQUEST  (W_DHCP_CNT + 8)
#define D_CNT_ACK      (W_DHCP_CNT + 12)
#define D_CNT_NAK      (W_DHCP_CNT + 16)
#define D_CNT_BAD      (W_DHCP_CNT + 20)
#define FALLBACK_MS    192000u

static struct {
    uint8_t  st, src, tries, link, have_lease;
    uint32_t xid, lfsr;
    uint32_t offer_ip, server, ip, mask, gw, dns, ntp, lease_s;
    uint32_t t_next, t1, t2, t_end, t_nolease, t_sec;
    uint32_t backoff_s;
} d;

static uint32_t rnd(void)
{
    d.lfsr ^= d.lfsr << 13; d.lfsr ^= d.lfsr >> 17; d.lfsr ^= d.lfsr << 5;
    return d.lfsr;
}

static void publish(void)
{
    uint32_t a = W_DHCP;
    uint32_t left = 0, l1 = 0, l2 = 0;
    if (d.have_lease) {
        if ((int32_t)(d.t_end - now_ms) > 0) left = (d.t_end - now_ms) / 1000u;
        if ((int32_t)(d.t1 - now_ms) > 0)    l1 = (d.t1 - now_ms) / 1000u;
        if ((int32_t)(d.t2 - now_ms) > 0)    l2 = (d.t2 - now_ms) / 1000u;
    }
    win_wr(a, ((uint32_t)d.st << 24) | ((uint32_t)d.src << 16));
    win_wr(a + 4, my_ip); win_wr(a + 8, my_mask); win_wr(a + 12, my_gw);
    win_wr(a + 16, d.src == 1 ? d.dns : 0); win_wr(a + 20, d.src == 1 ? d.ntp : 0);
    win_wr(a + 24, d.src == 1 ? d.server : 0);
    win_wr(a + 28, d.have_lease ? d.lease_s : 0);
    win_wr(a + 32, l1); win_wr(a + 36, l2); win_wr(a + 40, left);
}

static void publish(void);
static void set_state(uint8_t st)
{
    if (st != d.st) { d.st = st; publish(); fw_event(EV_DHCP); }
}

static void apply(uint8_t src, uint32_t ip, uint32_t mask, uint32_t gw)
{
    if (ip != my_ip) { arp_flush(); }
    d.src = src; my_ip = ip; my_mask = mask; my_gw = gw;
    io_wr(IO_LOCAL_IP, ip);
    fw_event(EV_DHCP);
}

static void drop_lease(void)
{
    d.have_lease = 0;
    d.t_nolease = now_ms;                                     /* the static fallback counts from here */
    if (d.src == 1) apply(0, 0, 0, 0);
}

/* ---- message builder: bytes from UDP payload offset 42, checksum accumulated */
static int ts; static uint32_t tsum;
static void p8(unsigned off, uint32_t v) { tx8(ts, 42 + off, v); tsum += (off & 1u) ? (v & 0xFFu) : (v & 0xFFu) << 8; }
static void p32(unsigned off, uint32_t v) { p8(off, v >> 24); p8(off + 1, v >> 16); p8(off + 2, v >> 8); p8(off + 3, v); }

static int send_msg(uint8_t type, int unicast)
{
    uint8_t mac[6]; unsigned i, o; uint32_t dst = 0xFFFFFFFFu, ciaddr = 0;
    static const uint8_t prl[7] = { 1, 3, 6, 42, 51, 58, 59 };
    if (unicast) {
        dst = d.server;
        if (!arp_lookup(next_hop(dst), mac)) return 0;
    } else for (i = 0; i < 6; i++) mac[i] = 0xFF;
    if (d.st == D_RENEWING || d.st == D_REBINDING) ciaddr = d.ip;
    ts = tx_begin(); tsum = 0;
    tx_eth(ts, mac, 0x0800);
    {   /* IP source: our address only when renewing/rebinding, else 0.0.0.0 */
        uint32_t save = my_ip;
        my_ip = ciaddr;
        tx_ip(ts, dst, 17, 8u + 300u);
        my_ip = save;
    }
    for (i = 0; i < 300; i++) p8(i, 0);
    tsum = udp_pseudo(ciaddr, dst, 308u) + 68u + 67u + 308u;
    p8(0, 1); p8(1, 1); p8(2, 6); p32(4, d.xid);
    if (!unicast && !ciaddr) p8(10, 0x80);                    /* broadcast flag */
    p32(12, ciaddr);
    for (i = 0; i < 6; i++) p8(28 + i, my_mac[i]);
    p32(236, 0x63825363u);
    o = 240;
    p8(o++, 53); p8(o++, 1); p8(o++, type);
    p8(o++, 61); p8(o++, 7); p8(o++, 1); for (i = 0; i < 6; i++) p8(o++, my_mac[i]);
    p8(o++, 12); p8(o++, HOSTNAME_LEN); for (i = 0; i < HOSTNAME_LEN; i++) p8(o++, (uint8_t)HOSTNAME[i]);
    p8(o++, 55); p8(o++, 7); for (i = 0; i < 7; i++) p8(o++, prl[i]);
    if (type == 3 && (d.st == D_REQUESTING || d.st == D_INIT_REBOOT)) {
        p8(o++, 50); p8(o++, 4); p32(o, d.st == D_REQUESTING ? d.offer_ip : d.ip); o += 4;
    }
    if (type == 3 && d.st == D_REQUESTING) { p8(o++, 54); p8(o++, 4); p32(o, d.server); o += 4; }
    p8(o, 255);
    {   uint16_t c = (uint16_t)~csum_fold(tsum);
        udp_header(ts, 68, 67, 300, c ? c : 0xFFFFu); }
    tx_send(ts, 42 + 300);
    wcnt_inc(type == 1 ? D_CNT_DISCOVER : D_CNT_REQUEST);
    return 1;
}

static void start_discover(void)
{
    d.xid = rnd(); d.tries = 0; d.backoff_s = 4;
    set_state(D_SELECTING);
    send_msg(1, 0);
    d.t_next = now_ms + d.backoff_s * 1000u + (rnd() & 1023u);
}

void dhcp_reset(void)
{
    uint32_t i;
    d.lfsr = 0x4D520000u ^ win_rd(W_BOOT_COUNT) ^ now_us();
    for (i = 0; i < 6; i++) d.lfsr = (d.lfsr << 5) ^ (d.lfsr >> 27) ^ my_mac[i];
    if (!d.lfsr) d.lfsr = 1;
    d.st = D_INIT; d.src = 0; d.have_lease = 0; d.link = 0;
    d.t_nolease = now_ms; d.t_sec = now_ms; d.t_next = now_ms; d.tries = 0; d.backoff_s = 4;
    my_ip = my_mask = my_gw = 0; io_wr(IO_LOCAL_IP, 0);
    publish();
}

static void bind_lease(const frame_t *f, unsigned b, uint32_t src)
{
    unsigned o = 240, end;
    uint32_t t1 = 0, t2 = 0;
    d.ip = fb32(f, b + 16); d.mask = 0xFFFFFF00u; d.gw = 0; d.dns = 0; d.ntp = 0; d.lease_s = 3600;
    d.server = src;
    end = (unsigned)(f->len - b);
    while (o + 1 < end) {
        uint8_t c = fb(f, b + o), l;
        if (c == 255) break;
        if (c == 0) { o++; continue; }
        l = fb(f, b + o + 1);
        if (l >= 4) {
            uint32_t v = fb32(f, b + o + 2);
            switch (c) {
            case 1: d.mask = v; break;   case 3: d.gw = v; break;     case 6: d.dns = v; break;
            case 42: d.ntp = v; break;   case 51: d.lease_s = v; break;
            case 54: d.server = v; break; case 58: t1 = v; break;     case 59: t2 = v; break;
            default: break;
            }
        }
        o += 2u + l;
    }
    if (d.lease_s > 1700000u) d.lease_s = 1700000u;           /* ms deadlines stay < 2^31 */
    if (!t1 || t1 >= d.lease_s) t1 = d.lease_s / 2u;
    if (!t2 || t2 >= d.lease_s || t2 <= t1) t2 = d.lease_s - (d.lease_s >> 3);
    d.t1 = now_ms + t1 * 1000u; d.t2 = now_ms + t2 * 1000u; d.t_end = now_ms + d.lease_s * 1000u;
    d.have_lease = 1;
    apply(1, d.ip, d.mask, d.gw);
    set_state(D_BOUND);
    d.t_next = d.t1;
    publish();
}

void dhcp_rx(const frame_t *f, unsigned o, unsigned ulen, uint32_t src)
{
    unsigned b = o + 8, i, opt = 240, end = o + ulen;
    uint8_t type = 0; uint32_t server = 0;
    if (d.st == D_STATIC || d.st == D_INIT) return;
    if (ulen < 8 + 244 || fb(f, b) != 2 || fb32(f, b + 4) != d.xid || fb32(f, b + 236) != 0x63825363u) {
        wcnt_inc(D_CNT_BAD); return;
    }
    for (i = 0; i < 6; i++) if (fb(f, b + 28 + i) != my_mac[i]) { wcnt_inc(D_CNT_BAD); return; }
    while (b + opt + 1 < end) {
        uint8_t c = fb(f, b + opt), l;
        if (c == 255) break;
        if (c == 0) { opt++; continue; }
        l = fb(f, b + opt + 1);
        if (c == 53 && l >= 1) type = fb(f, b + opt + 2);
        if (c == 54 && l >= 4) server = fb32(f, b + opt + 2);
        opt += 2u + l;
    }
    if (type == 2 && d.st == D_SELECTING) {
        wcnt_inc(D_CNT_OFFER);
        d.offer_ip = fb32(f, b + 16); d.server = server ? server : src;
        set_state(D_REQUESTING); d.tries = 1;
        send_msg(3, 0);
        d.t_next = now_ms + 4000u;
    } else if (type == 5 && (d.st == D_REQUESTING || d.st == D_RENEWING || d.st == D_REBINDING || d.st == D_INIT_REBOOT)) {
        wcnt_inc(D_CNT_ACK);
        bind_lease(f, b, server ? server : src);
    } else if (type == 6 && (d.st == D_REQUESTING || d.st == D_RENEWING || d.st == D_REBINDING || d.st == D_INIT_REBOOT)) {
        wcnt_inc(D_CNT_NAK);
        drop_lease();
        set_state(D_INIT);
        d.t_next = now_ms + (rnd() & 1023u);
    } else if (type == 2 || type == 5 || type == 6) {
        /* valid but unexpected in this state: ignored */
    } else wcnt_inc(D_CNT_BAD);
    publish();
}

void dhcp_tick(void)
{
    uint8_t ctl = win_rd8(W_MAC_LO + 2);
    int link = (ctl >> 3) & 1;
    if (ctl & 4u) {                                           /* static only */
        if (d.st != D_STATIC || my_ip != win_rd(W_STATIC_IP)) {
            set_state(D_STATIC);
            apply(2, win_rd(W_STATIC_IP), win_rd(W_STATIC_MASK), win_rd(W_STATIC_GW));
            publish();
        }
        return;
    }
    if (d.st == D_STATIC) { apply(0, 0, 0, 0); set_state(D_INIT); d.t_next = now_ms; d.t_nolease = now_ms; }

    if (link != d.link) {
        d.link = (uint8_t)link;
        if (link) {
            if (d.have_lease && (int32_t)(d.t_end - now_ms) > 0) {
                set_state(D_INIT_REBOOT); d.tries = 0; d.xid = rnd(); d.t_next = now_ms;
            } else if (d.st != D_INIT) { set_state(D_INIT); d.t_next = now_ms; }
        }
    }
    /* static fallback, DHCP keeps going */
    if ((ctl & 2u) && d.src == 0 && (uint32_t)(now_ms - d.t_nolease) >= FALLBACK_MS) {
        apply(2, win_rd(W_STATIC_IP), win_rd(W_STATIC_MASK), win_rd(W_STATIC_GW));
    }
    /* lease expiry in any state */
    if (d.have_lease && (int32_t)(now_ms - d.t_end) >= 0) {
        drop_lease(); set_state(D_INIT); d.t_next = now_ms;
    }
    if (link && (int32_t)(now_ms - d.t_next) >= 0) switch (d.st) {
    case D_INIT:
        start_discover(); break;
    case D_SELECTING:
        d.xid = rnd();
        send_msg(1, 0);
        if (d.backoff_s < 64u) d.backoff_s <<= 1;
        d.t_next = now_ms + d.backoff_s * 1000u + (rnd() & 1023u);
        break;
    case D_REQUESTING:
        if (++d.tries > 4) { set_state(D_INIT); d.t_next = now_ms; break; }
        send_msg(3, 0); d.t_next = now_ms + 4000u; break;
    case D_BOUND:
        if ((int32_t)(now_ms - d.t1) >= 0) { set_state(D_RENEWING); d.xid = rnd(); d.t_next = now_ms; }
        else d.t_next = d.t1;
        break;
    case D_RENEWING:
        if ((int32_t)(now_ms - d.t2) >= 0) { set_state(D_REBINDING); d.xid = rnd(); d.t_next = now_ms; break; }
        if (!send_msg(3, 1)) { d.t_next = now_ms + 1000u; break; }
        {   uint32_t half = (d.t2 - now_ms) / 2u;
            d.t_next = now_ms + (half > 60000u ? half : 60000u); }
        if ((int32_t)(d.t_next - d.t2) > 0) d.t_next = d.t2;
        break;
    case D_REBINDING:
        send_msg(3, 0);
        {   uint32_t half = (d.t_end - now_ms) / 2u;
            d.t_next = now_ms + (half > 60000u ? half : 60000u); }
        if ((int32_t)(d.t_next - d.t_end) > 0) d.t_next = d.t_end;
        break;
    case D_INIT_REBOOT:
        if (++d.tries > 3) {                                  /* no answer: keep the lease */
            set_state(D_BOUND); d.t_next = d.t1; break;
        }
        send_msg(3, 0); d.t_next = now_ms + 4000u; break;
    default: break;
    }
    if ((uint32_t)(now_ms - d.t_sec) >= 1000u) { d.t_sec = now_ms; publish(); }
}
