/* MRV308_Rebuild soft-CPU firmware: 8-slot TCP. Behaviour of rtl/tcp_engine.v (docs/03 §2.5):
 *   slots 0..5 HTTP (passive), 6 iperf3 control, 7 iperf3 data (WS 7, MSS 1460, fast path);
 *   stateless busy responder beyond capacity (HTTP 503 page / iperf3 ACCESS_DENIED 0xFF + FIN);
 *   rings addressed by sequence number, go-back-N retransmission, RTO doubling, idle timeouts;
 *   no delayed ACK, SACK, timestamps, urgent data; out-of-order segments get a duplicate ACK.
 * The RX ring of slot n is ring bytes 0..511, its TX ring 512..1023; mrv_soc keeps the
 * pointers the GD32 moves (RX_RD, TX_WR, TX_CM) and the firmware moves RX_WR and TX_UNA. */
#include "tcp.h"
#include "fw.h"
#include "busy503.h"

#define NS 8
#define MSS_TX 512u
#define TIME_WAIT_MS 2000u
#define F_FIN 0x01u
#define F_SYN 0x02u
#define F_RST 0x04u
#define F_PSH 0x08u
#define F_ACK 0x10u

typedef struct {
    uint8_t  st, fl, ws_ok, peer_ws, close_req, fin_sent, got_data, retx, tries, ack_now, have_mac, active, rto_on;
    uint8_t  mac[6];
    uint32_t pip;
    uint16_t pport, lport, pmss, pwnd_raw;
    uint32_t iss, una, nxt, max, rcv, tx0, pwnd, fin_seq;
    uint32_t rto, rto_at, idle_at, tw_at;
} tcb_t;

static tcb_t tc[NS];
static uint32_t rs;                                  /* xorshift state: ISS and busy cookies */

static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static uint32_t rto_init(void) { uint32_t v = win_rd(W_TCP_RTO) >> 16; return v ? v : 200u; }
static unsigned rto_max(void) { return (win_rd(W_TCP_RTO) >> 8) & 7u; }
static uint32_t idle_ms(const tcb_t *t)
{
    uint32_t w = win_rd(W_TCP_IDLE);
    return t->got_data ? (w & 0xFFFFu) : (w >> 16);
}
static unsigned rx_free(int n)
{
    unsigned u = (io_rd(IO_PTR(n, P_RX_WR)) - io_rd(IO_PTR(n, P_RX_RD))) & 1023u;
    return u >= RING_BYTES ? 0 : RING_BYTES - u;
}

/* ---- segment builder. Payload from slot 'ring' TX ring at pointer rptr, or from p. */
static void emit(const uint8_t *mac, uint32_t ip, uint16_t lp, uint16_t pp, uint32_t seq, uint32_t ack,
                 uint8_t flags, uint16_t wnd, uint16_t mss, uint8_t ws, int ring, uint32_t rptr,
                 const uint8_t *p, unsigned plen)
{
    unsigned hl = 20u + (mss ? 4u : 0u) + (ws ? 4u : 0u), o = 54, i;
    int s = tx_begin();
    uint32_t sum;
    tx_eth(s, mac, 0x0800); tx_ip(s, ip, 6, hl + plen);
    sum = csum32(csum32(6u + hl + plen, my_ip), ip) + lp + pp;
    sum = csum32(csum32(sum, seq), ack) + (((hl / 4u) << 12) | flags) + wnd;
    tx16(s, 34, lp); tx16(s, 36, pp); tx32(s, 38, seq); tx32(s, 42, ack);
    tx16(s, 46, ((hl / 4u) << 12) | flags); tx16(s, 48, wnd); tx16(s, 52, 0);
    if (mss) { tx16(s, o, 0x0204); tx16(s, o + 2, mss); sum += 0x0204u + mss; o += 4; }
    if (ws)  { tx16(s, o, 0x0103); tx16(s, o + 2, 0x0300u | ws); sum += 0x0103u + (0x0300u | ws); o += 4; }
    for (i = 0; i < plen; i++) {
        uint8_t b = ring >= 0 ? ring_rd(ring, RING_BYTES + ((rptr + i) & (RING_BYTES - 1u))) : p[i];
        tx8(s, o + i, b);
        sum += (i & 1u) ? b : (uint32_t)b << 8;
    }
    tx16(s, 50, (uint16_t)~csum_fold(sum));
    tx_send(s, o + plen);
    cnt_inc(C_TCP_TX);
    if (flags & F_RST) cnt_inc(C_TCP_RST);
}

static int need_mac(tcb_t *t)
{
    if (!t->have_mac) t->have_mac = (uint8_t)arp_lookup(next_hop(t->pip), t->mac);
    return t->have_mac;
}

static uint16_t adv(int n)
{
    unsigned w = rx_free(n);
    return (uint16_t)(tc[n].ws_ok ? (w >> 7) : w);
}

static void seg(int n, uint8_t flags, uint32_t seq, unsigned dlen)
{
    tcb_t *t = &tc[n];
    if (!need_mac(t)) return;
    emit(t->mac, t->pip, t->lport, t->pport, seq, (flags & F_ACK) ? t->rcv : 0, flags, adv(n), 0, 0,
         n, (seq - t->tx0) & 1023u, 0, dlen);
    if (flags & F_ACK) t->ack_now = 0;
}

static void send_syn(int n)
{
    tcb_t *t = &tc[n];
    int ack = t->st == T_SYN_RCVD;
    uint8_t ws = (n == 7 && (!ack || t->ws_ok)) ? 7 : 0;
    if (!need_mac(t)) return;
    emit(t->mac, t->pip, t->lport, t->pport, t->iss, ack ? t->rcv : 0, ack ? (F_SYN | F_ACK) : F_SYN,
         (uint16_t)rx_free(n), n == 7 ? 1460 : 536, ws, -1, 0, 0, 0);
}

static void reset_ptrs(int n)
{
    unsigned k;
    for (k = 0; k < 5; k++) io_wr(IO_PTR(n, k), 0);
}

static void status(int n)
{
    tcb_t *t = &tc[n];
    /* TX_FREE enable first: when the GD32 sees ESTABLISHED, TX_FREE is already valid */
    win_wr(W_SLOT(n) + 4, ((t->st == T_ESTABLISHED || t->st == T_CLOSE_WAIT) && !t->close_req) ? 1u : 0u);
    win_wr(W_SLOT(n), ((uint32_t)t->st << 24) | ((uint32_t)t->fl << 16));
}

static void closed(int n, uint8_t flags)
{
    tcb_t *t = &tc[n];
    t->st = T_CLOSED; t->fl |= flags; t->rto_on = 0; t->close_req = 0;
    status(n);
}

static void abort_slot(int n, uint8_t flags)
{
    tcb_t *t = &tc[n];
    if (t->st != T_SYN_SENT && t->st != T_CLOSED && need_mac(t))
        emit(t->mac, t->pip, t->lport, t->pport, t->nxt, t->rcv, F_RST | F_ACK, 0, 0, 0, -1, 0, 0, 0);
    closed(n, flags);
}

static void parse_opts(const frame_t *f, unsigned o, unsigned doff, uint16_t *mss, int *ws)
{
    unsigned i = 20;
    *mss = 536; *ws = -1;
    while (i < doff) {
        uint8_t k = fb(f, o + i), l;
        if (k == 0) break;
        if (k == 1) { i++; continue; }
        if (i + 1 >= doff) break;
        l = fb(f, o + i + 1);
        if (l < 2) break;
        if (k == 2 && l == 4) *mss = fb16(f, o + i + 2);
        if (k == 3 && l == 3) *ws = fb(f, o + i + 2) > 14 ? 14 : fb(f, o + i + 2);
        i += l;
    }
}

static void new_conn(int n, uint32_t pip, uint16_t pport, uint16_t lport)
{
    tcb_t *t = &tc[n];
    uint8_t fl = t->fl;
    unsigned i;
    for (i = 0; i < sizeof *t; i++) ((uint8_t *)t)[i] = 0;
    t->fl = fl; t->pip = pip; t->pport = pport; t->lport = lport;
    t->iss = rnd(); t->una = t->iss; t->nxt = t->max = t->iss + 1u; t->tx0 = t->iss + 1u;
    t->rto = rto_init(); t->rto_on = 1; t->rto_at = now_ms + t->rto;
    t->idle_at = now_ms + idle_ms(t); t->pmss = 536;
    reset_ptrs(n);
}

/* ---- no slot, no listener: RST (RFC 793 reset generation) */
static void rst_reply(const uint8_t *mac, uint32_t src, uint16_t sp, uint16_t dp, uint32_t seq, uint32_t ack,
                      uint8_t fl, unsigned dlen)
{
    if (fl & F_RST) return;
    cnt_inc(C_TCP_NOSLOT);
    if (fl & F_ACK) emit(mac, src, dp, sp, ack, 0, F_RST, 0, 0, 0, -1, 0, 0, 0);
    else emit(mac, src, dp, sp, 0, seq + dlen + ((fl & F_SYN) ? 1u : 0u) + ((fl & F_FIN) ? 1u : 0u),
              F_RST | F_ACK, 0, 0, 0, -1, 0, 0, 0);
}

/* ---- stateless busy responder */
static uint32_t cookie(uint32_t ip, uint16_t sp, uint16_t dp)
{
    uint32_t x = ip ^ ((uint32_t)sp << 16 | dp) ^ 0x9E3779B9u ^ (rs & 0xFFFF0000u) ^ (rs >> 16);
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return x;
}
static uint32_t busy_key;

static void busy_rx(const uint8_t *mac, uint32_t src, uint16_t sp, uint16_t dp, uint32_t seq, uint32_t ack,
                    uint8_t fl, unsigned dlen, int http)
{
    uint32_t ck = cookie(src ^ busy_key, sp, dp);
    unsigned plen = http ? BUSY503_LEN : 1u;
    static const uint8_t deny = 0xFF;
    if ((fl & (F_SYN | F_ACK)) == F_SYN) {
        cnt_inc(C_TCP_BUSY);
        emit(mac, src, dp, sp, ck, seq + 1u, F_SYN | F_ACK, 512, 536, 0, -1, 0, 0, 0);
    } else if ((fl & F_ACK) && ack == ck + 1u) {
        emit(mac, src, dp, sp, ck + 1u, seq + dlen + ((fl & F_FIN) ? 1u : 0u), F_ACK | F_PSH | F_FIN, 512, 0, 0,
             -1, 0, http ? busy503 : &deny, plen);
    } else if ((fl & F_ACK) && ack == ck + plen + 2u) {
        if (fl & F_FIN) emit(mac, src, dp, sp, ck + plen + 2u, seq + dlen + 1u, F_ACK, 512, 0, 0, -1, 0, 0, 0);
    } else rst_reply(mac, src, sp, dp, seq, ack, fl, dlen);
}

/* ---- segment for an existing slot */
static void slot_rx(int n, const frame_t *f, unsigned o, unsigned doff, unsigned dlen,
                    uint32_t seq, uint32_t ack, uint8_t fl, uint16_t wnd)
{
    tcb_t *t = &tc[n];
    t->idle_at = now_ms + idle_ms(t);
    if (fl & F_RST) {
        if (t->st == T_SYN_SENT) { if ((fl & F_ACK) && ack == t->iss + 1u) closed(n, TF_RST | TF_CLOSED); return; }
        if ((uint32_t)(seq - t->rcv) <= 1024u) {
            if (t->st == T_SYN_RCVD && !t->active) { t->st = T_CLOSED; status(n); }   /* half-open: freed quietly */
            else closed(n, TF_RST | TF_CLOSED);
        }
        return;
    }
    if (t->st == T_SYN_SENT) {
        if ((fl & (F_SYN | F_ACK)) == (F_SYN | F_ACK) && ack == t->iss + 1u) {
            uint16_t mss; int ws;
            parse_opts(f, o, doff, &mss, &ws);
            t->pmss = mss; t->ws_ok = (n == 7 && ws >= 0); t->peer_ws = t->ws_ok ? (uint8_t)ws : 0;
            t->rcv = seq + 1u; t->una = ack; t->pwnd = wnd; t->pwnd_raw = wnd;
            t->st = T_ESTABLISHED; t->fl |= TF_CONN; t->ack_now = 1; t->rto_on = 0; t->tries = 0;
            status(n);
        } else if (fl & F_ACK) {
            emit(t->mac, t->pip, t->lport, t->pport, ack, 0, F_RST, 0, 0, 0, -1, 0, 0, 0);
        }
        return;
    }
    if (fl & F_SYN) {
        if (t->st == T_SYN_RCVD && seq + 1u == t->rcv) send_syn(n);
        else t->ack_now = 1;
        return;
    }
    if (!(fl & F_ACK)) return;
    if (t->st == T_SYN_RCVD) {
        if (ack != t->iss + 1u) {
            emit(t->mac, t->pip, t->lport, t->pport, ack, 0, F_RST, 0, 0, 0, -1, 0, 0, 0);
            return;
        }
        t->una = ack; t->st = T_ESTABLISHED; t->fl |= TF_CONN; t->rto_on = 0; t->tries = 0; t->rto = rto_init();
        status(n);
    }
    if ((int32_t)(ack - t->una) > 0 && (int32_t)(ack - t->max) <= 0) {
        uint32_t a;
        t->una = ack; t->tries = 0; t->rto = rto_init();
        if (t->una == t->max) t->rto_on = 0; else { t->rto_on = 1; t->rto_at = now_ms + t->rto; }
        if ((int32_t)(t->nxt - t->una) < 0) t->nxt = t->una;
        a = (t->fin_sent && t->una == t->fin_seq + 1u) ? t->fin_seq : t->una;
        io_wr(IO_PTR(n, P_TX_UNA), (a - t->tx0) & 1023u);
        if (t->fin_sent && t->una == t->fin_seq + 1u) {
            if (t->st == T_FIN_WAIT_1) t->st = T_FIN_WAIT_2;
            else if (t->st == T_CLOSING) { t->st = T_TIME_WAIT; t->tw_at = now_ms + TIME_WAIT_MS; }
            else if (t->st == T_LAST_ACK) { closed(n, TF_CLOSED); return; }
        }
    }
    t->pwnd_raw = wnd;
    t->pwnd = t->ws_ok ? ((uint32_t)wnd << t->peer_ws) : wnd;
    if (dlen || (fl & F_FIN)) {
        int rx_ok = t->st == T_ESTABLISHED || t->st == T_FIN_WAIT_1 || t->st == T_FIN_WAIT_2;
        if (seq == t->rcv && rx_ok) {
            unsigned k = 0, j;
            if (dlen) {
                unsigned wr = io_rd(IO_PTR(n, P_RX_WR)), fr = rx_free(n);
                k = dlen < fr ? dlen : fr;
                for (j = 0; j < k; j++) ring_wr(n, (wr + j) & (RING_BYTES - 1u), fb(f, o + doff + j));
                io_wr(IO_PTR(n, P_RX_WR), (wr + k) & 1023u);
                t->rcv += k;
                if (k) t->got_data = 1;
            }
            if ((fl & F_FIN) && k == dlen) {
                t->rcv++; t->fl |= TF_FIN;
                if (t->st == T_ESTABLISHED) t->st = T_CLOSE_WAIT;
                else if (t->st == T_FIN_WAIT_1) t->st = T_CLOSING;
                else { t->st = T_TIME_WAIT; t->tw_at = now_ms + TIME_WAIT_MS; }
            }
        } else if (seq != t->rcv) cnt_inc(C_TCP_OOO);
        t->ack_now = 1;
    }
    status(n);
}

void tcp_rx(const frame_t *f, unsigned o, unsigned n, uint32_t src, uint32_t l4)
{
    uint16_t sp, dp, wnd; uint32_t seq, ack, ports; uint8_t fl, lst, mac[6];
    unsigned doff, dlen, i;
    int slot = -1, kind = 0;
    if (n < 20 || csum_fold(l4 + csum32(csum32(6u + n, src), my_ip)) != 0xFFFFu) { cnt_inc(C_TCP_BAD); return; }
    cnt_inc(C_TCP_RX);
    sp = fb16(f, o); dp = fb16(f, o + 2); seq = fb32(f, o + 4); ack = fb32(f, o + 8);
    doff = (fb(f, o + 12) >> 4) * 4u; fl = fb(f, o + 13); wnd = fb16(f, o + 14);
    if (doff < 20 || doff > n) { cnt_inc(C_TCP_BAD); return; }
    dlen = n - doff;
    for (i = 0; i < NS; i++)
        if (tc[i].st != T_CLOSED && tc[i].pip == src && tc[i].pport == sp && tc[i].lport == dp) {
            if (tc[i].st != T_FASTPATH) slot_rx((int)i, f, o, doff, dlen, seq, ack, fl, wnd);
            return;
        }
    for (i = 0; i < 6; i++) mac[i] = fb(f, 6 + i);
    ports = win_rd(W_TCP_PORTS); lst = win_rd8(W_TCP_LISTEN);
    if ((lst & 1u) && dp == (ports >> 16)) kind = 1;
    else if ((lst & 2u) && dp == (ports & 0xFFFFu)) kind = 2;
    if ((fl & (F_SYN | F_ACK | F_RST)) == F_SYN && kind) {
        if (kind == 1) { for (i = 0; i < 6; i++) if (tc[i].st == T_CLOSED && !tc[i].fl) { slot = (int)i; break; } }
        else if ((lst & 4u) && tc[6].st != T_CLOSED && tc[6].pip == src && tc[7].st == T_CLOSED && !tc[7].fl) slot = 7;
        else if (tc[6].st == T_CLOSED && !tc[6].fl) slot = 6;
        if (slot >= 0) {
            tcb_t *t = &tc[slot]; uint16_t mss; int ws;
            new_conn(slot, src, sp, dp);
            for (i = 0; i < 6; i++) t->mac[i] = mac[i];
            t->have_mac = 1;
            parse_opts(f, o, doff, &mss, &ws);
            t->pmss = mss; t->ws_ok = (slot == 7 && ws >= 0); t->peer_ws = t->ws_ok ? (uint8_t)ws : 0;
            t->rcv = seq + 1u; t->pwnd = wnd; t->pwnd_raw = wnd;
            t->st = T_SYN_RCVD;
            cnt_inc(C_TCP_ACCEPT);
            send_syn(slot);
            status(slot);
            return;
        }
    }
    if (kind) busy_rx(mac, src, sp, dp, seq, ack, fl, dlen, kind == 1);
    else rst_reply(mac, src, sp, dp, seq, ack, fl, dlen);
}

/* ---- GD32 commands */
static void select_win(int n)
{
    tcb_t *t = &tc[n];
    win_wr(W_TCP_WIN, ((uint32_t)n << 24) | ((uint32_t)t->st << 16) | ((uint32_t)(t->ws_ok ? 1u : 0u) << 8) | t->peer_ws);
    win_wr(W_TCP_WIN + 4, t->pip);
    win_wr(W_TCP_WIN + 8, ((uint32_t)t->pport << 16) | t->lport);
    win_wr(W_TCP_WIN + 12, t->una);
    win_wr(W_TCP_WIN + 16, t->nxt);
    win_wr(W_TCP_WIN + 20, t->rcv);
    win_wr(W_TCP_WIN + 24, ((uint32_t)t->pwnd_raw << 16) | t->pmss);
    win_wr(W_TCP_WIN + 28, (uint32_t)t->retx << 24);
}

void tcp_cmd(unsigned data)
{
    int n = (int)((data >> 3) & 7u);
    tcb_t *t = &tc[n];
    switch (data & 7u) {
    case TC_CLOSE:
        if (t->st == T_SYN_RCVD || t->st == T_ESTABLISHED || t->st == T_CLOSE_WAIT) {
            t->close_req = 1;
            io_wr(IO_PTR(n, P_TX_CM), io_rd(IO_PTR(n, P_TX_WR)));
        } else if (t->st == T_SYN_SENT) closed(n, TF_CLOSED);
        break;
    case TC_ABORT:
        if (t->st == T_SYN_SENT) closed(n, TF_CLOSED);
        else if (t->st != T_CLOSED) abort_slot(n, TF_TIMEOUT | TF_CLOSED);
        break;
    case TC_CONNECT:
        if (t->st == T_CLOSED && !t->fl) {
            uint32_t pr = win_rd(W_TCP_CMD_PORTS);
            new_conn(n, win_rd(W_TCP_CMD_IP), (uint16_t)(pr >> 16), (uint16_t)pr);
            t->active = 1; t->st = T_SYN_SENT;
            send_syn(n);
        }
        break;
    case TC_ACK_EVENT:
        t->fl = 0; break;
    case TC_SELECT:
        select_win(n); break;
    case TC_FP_HANDOFF:
        if (n == 7 && t->st == T_ESTABLISHED) { t->st = T_FASTPATH; t->rto_on = 0; }
        break;
    case TC_FP_RESUME:
        if (n == 7 && t->st == T_FASTPATH) {
            uint32_t w = io_rd(IO_PTR(n, P_TX_WR));
            t->una = t->nxt = t->max = win_rd(W_TCP_FP_SND);
            t->rcv = win_rd(W_TCP_FP_RCV);
            t->tx0 = t->una - w;
            io_wr(IO_PTR(n, P_TX_UNA), w); io_wr(IO_PTR(n, P_TX_CM), w);
            t->fin_sent = 0; t->rto_on = 0; t->tries = 0;
            t->st = T_ESTABLISHED; t->ack_now = 1; t->idle_at = now_ms + idle_ms(t);
        }
        break;
    default: break;
    }
    status(n);
}

/* ---- timers (called once per ms) */
void tcp_tick(void)
{
    int n;
    for (n = 0; n < NS; n++) {
        tcb_t *t = &tc[n];
        if (t->st == T_CLOSED || t->st == T_FASTPATH) continue;
        if (t->st == T_TIME_WAIT) {
            if ((int32_t)(now_ms - t->tw_at) >= 0) closed(n, TF_CLOSED);
            continue;
        }
        if (t->st != T_SYN_SENT && (int32_t)(now_ms - t->idle_at) >= 0) {
            if (t->st == T_SYN_RCVD && !t->active) { t->st = T_CLOSED; t->rto_on = 0; status(n); }   /* half-open: freed quietly */
            else abort_slot(n, TF_TIMEOUT | TF_CLOSED);
            continue;
        }
        if (t->rto_on && (int32_t)(now_ms - t->rto_at) >= 0) {
            if (++t->tries > rto_max()) {
                if (t->st == T_SYN_RCVD && !t->active) { t->st = T_CLOSED; status(n); }
                else abort_slot(n, TF_TIMEOUT | TF_CLOSED);
                continue;
            }
            cnt_inc(C_TCP_RETX);
            if (t->retx < 255) t->retx++;
            t->rto = t->rto < 30000u ? t->rto * 2u : 60000u;
            t->rto_at = now_ms + t->rto;
            if (t->st == T_SYN_SENT || t->st == T_SYN_RCVD) send_syn(n);
            else {
                t->nxt = t->una;                                       /* go-back-N */
                if (t->fin_sent && (int32_t)(t->una - t->fin_seq) <= 0) t->fin_sent = 0;
            }
        }
    }
}

/* ---- transmit what the windows allow */
static void slot_out(int n)
{
    tcb_t *t = &tc[n];
    unsigned budget = 4;
    if (t->st == T_ESTABLISHED || t->st == T_CLOSE_WAIT || t->st == T_FIN_WAIT_1 ||
        t->st == T_CLOSING || t->st == T_LAST_ACK) {
        uint32_t una_d = (t->fin_sent && t->una == t->fin_seq + 1u) ? t->fin_seq : t->una;
        uint32_t up = (una_d - t->tx0) & 1023u;
        uint32_t dend = una_d + ((io_rd(IO_PTR(n, P_TX_CM)) - up) & 1023u);   /* TX_CM is frozen by CLOSE */
        while (budget-- && (int32_t)(dend - t->nxt) > 0 && t->have_mac) {
            uint32_t fl = t->nxt - t->una, len = dend - t->nxt;
            if (fl >= t->pwnd) break;
            if (len > MSS_TX) len = MSS_TX;
            if (len > t->pmss) len = t->pmss;
            if (len > t->pwnd - fl) len = t->pwnd - fl;
            seg(n, F_ACK | F_PSH, t->nxt, len);
            t->nxt += len;
            if ((int32_t)(t->nxt - t->max) > 0) t->max = t->nxt;
            if (!t->rto_on) { t->rto_on = 1; t->rto_at = now_ms + t->rto; }
        }
        if (t->close_req && !t->fin_sent && t->nxt == dend && t->have_mac) {
            t->fin_seq = t->nxt;
            seg(n, F_ACK | F_FIN, t->nxt, 0);
            t->nxt++; t->fin_sent = 1;
            if ((int32_t)(t->nxt - t->max) > 0) t->max = t->nxt;
            if (t->st == T_ESTABLISHED) t->st = T_FIN_WAIT_1;
            else if (t->st == T_CLOSE_WAIT) t->st = T_LAST_ACK;
            if (!t->rto_on) { t->rto_on = 1; t->rto_at = now_ms + t->rto; }
            status(n);
        }
    }
    if (t->ack_now && t->st != T_CLOSED && t->st != T_SYN_SENT && t->st != T_SYN_RCVD)
        seg(n, F_ACK, t->nxt, 0);
}

void tcp_output(void)
{
    int n;
    for (n = 0; n < NS; n++) if (tc[n].st != T_CLOSED && tc[n].st != T_FASTPATH) slot_out(n);
}

int tcp_attention(void)
{
    int n;
    for (n = 0; n < NS; n++) if (tc[n].fl) return 1;
    return 0;
}

void tcp_reset(void)
{
    int n;
    rs ^= now_us() ^ ((uint32_t)my_mac[4] << 8 | my_mac[5]) ^ 0x2545F491u;
    if (!rs) rs = 1;
    busy_key = rnd();
    for (n = 0; n < NS; n++) {
        unsigned i;
        for (i = 0; i < sizeof tc[n]; i++) ((uint8_t *)&tc[n])[i] = 0;
        reset_ptrs(n);
        status(n);
    }
}
