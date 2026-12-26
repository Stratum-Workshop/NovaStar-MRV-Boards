/* MRV308_Rebuild - iperf3 control protocol, server and client roles.
 * STATUS: written offline 2026-12-03, not compiled, not tested. See iperf3_ctrl.h.
 * Host unit tests: fw/test/test_iperf3.c I1-I15 (written 2026-12-04, not compiled, not run).
 *
 * Message flow implemented (VERIFY against the pinned esnet/iperf version):
 *
 * server (board)                              client (PC, stock iperf3)
 *   <- cookie[37]                              connect ctrl :5201
 *   -> PARAM_EXCHANGE
 *   <- u32 len, JSON parameters
 *   -> CREATE_STREAMS
 *   <- TCP: data connect + cookie[37] | UDP: 4-byte connect datagram
 *   -> (UDP) 4-byte reply = connect bytes reversed
 *   -> TEST_START, TEST_RUNNING                  data flows (fast path)
 *   <- TEST_END
 *   -> EXCHANGE_RESULTS
 *   <- u32 len, client JSON results
 *   -> u32 len, server JSON results
 *   -> DISPLAY_RESULTS
 *   <- IPERF_DONE
 * Busy server: -> ACCESS_DENIED, close.  Refusal: -> SERVER_ERROR, i32 i_errno, i32 errno.
 * The client role mirrors this flow.
 */
#include "iperf3_ctrl.h"
#include <string.h>

/* i_errno sent with SERVER_ERROR when parameters are outside this implementation's
 * profile (-P >1, --bidir, -n/-k, -O, auth, oversize -l). VERIFY: choose the
 * matching code from iperf_api.h of the pinned version so the client prints a
 * meaningful message. */
#ifndef IPERF3_IE_UNSUPPORTED
#define IPERF3_IE_UNSUPPORTED 0
#endif

/* ------------------------------------------------------------------ small helpers */
static void set_state(iperf3_ctx_t *c, iperf3_state_t s)
{
    c->st = s;
    c->state_since_ms = c->h.now_ms(c->h.user);
}

static int send_bytes(iperf3_ctx_t *c, const uint8_t *p, size_t n)
{
    /* The control slot TX ring is 1 KiB and the protocol never has more than one
     * message outstanding, so a refusal here is a protocol/resource fault. */
    return c->h.ctrl_send(c->h.user, p, n) < 0 ? -1 : 0;
}

static int send_state(iperf3_ctx_t *c, int s)
{
    uint8_t b = (uint8_t)(int8_t)s;
    return send_bytes(c, &b, 1);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* ---- minimal JSON writer (no printf: code size on a 64 KiB part) ---- */
typedef struct { char *p; size_t n, cap; int bad; } jb_t;

static void jb_raw(jb_t *b, const char *s)
{
    while (*s) { if (b->n + 1 >= b->cap) { b->bad = 1; return; } b->p[b->n++] = *s++; }
    b->p[b->n] = 0;
}

static void jb_u64(jb_t *b, uint64_t v)
{
    char t[21]; int i = 20; t[i] = 0;
    do { t[--i] = (char)('0' + (v % 10)); v /= 10; } while (v);
    jb_raw(b, &t[i]);
}

static void jb_i32(jb_t *b, int32_t v)
{
    if (v < 0) { jb_raw(b, "-"); jb_u64(b, (uint64_t)(-(int64_t)v)); } else jb_u64(b, (uint64_t)v);
}

static void jb_frac(jb_t *b, uint64_t whole, uint32_t frac, int digits)   /* whole.frac */
{
    char t[10]; int i;
    jb_u64(b, whole); jb_raw(b, ".");
    for (i = digits - 1; i >= 0; i--) { t[i] = (char)('0' + frac % 10); frac /= 10; }
    t[digits] = 0; jb_raw(b, t);
}

static void jb_key(jb_t *b, const char *k, int first)
{
    if (!first) jb_raw(b, ",");
    jb_raw(b, "\""); jb_raw(b, k); jb_raw(b, "\":");
}

/* ---- minimal JSON reader for flat iperf3 objects ---- */
static const char *json_val(const char *js, const char *key)
{
    size_t kl = strlen(key);
    const char *p = js;
    while ((p = strchr(p, '"')) != NULL) {
        if (strncmp(p + 1, key, kl) == 0 && p[1 + kl] == '"') {
            p += kl + 2;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
            if (*p != ':') continue;
            p++;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
            return p;
        }
        p++;
    }
    return NULL;
}

static int json_bool(const char *js, const char *key, int dflt)
{
    const char *v = json_val(js, key);
    if (!v) return dflt;
    if (strncmp(v, "true", 4) == 0) return 1;
    if (strncmp(v, "false", 5) == 0) return 0;
    if (*v >= '0' && *v <= '9') return *v != '0';
    return dflt;
}

/* Integer part only. Saturates at UINT64_MAX: a wrapped value could otherwise pass a
 * range check ("parallel":4294967297 used to read as 1). test_iperf3.c I6. */
static int json_u64(const char *js, const char *key, uint64_t *out)
{
    const char *v = json_val(js, key);
    uint64_t x = 0;
    if (!v || *v < '0' || *v > '9') return 0;
    while (*v >= '0' && *v <= '9') {
        unsigned d = (unsigned)(*v++ - '0');
        x = (x > (UINT64_MAX - d) / 10u) ? UINT64_MAX : x * 10u + d;
    }
    *out = x;
    return 1;
}

static int json_i32(const char *js, const char *key, int32_t *out)   /* saturates */
{
    const char *v = json_val(js, key);
    uint64_t x = 0; int neg = 0;
    if (!v) return 0;
    if (*v == '-') { neg = 1; v++; }
    if (*v < '0' || *v > '9') return 0;
    while (*v >= '0' && *v <= '9') {
        x = x * 10u + (uint64_t)(*v++ - '0');
        if (x > 2147483648ull) x = 2147483648ull;
    }
    if (neg) *out = x >= 2147483648ull ? INT32_MIN : -(int32_t)x;
    else     *out = x >  2147483647ull ? INT32_MAX : (int32_t)x;
    return 1;
}

static void json_str(const char *js, const char *key, char *out, size_t cap)
{
    const char *v = json_val(js, key);
    size_t i = 0;
    out[0] = 0;
    if (!v || *v != '"') return;
    v++;
    while (*v && *v != '"' && i + 1 < cap) out[i++] = *v++;
    out[i] = 0;
}

/* ------------------------------------------------------------------ job end */
static void stop_fp(iperf3_ctx_t *c)            /* stop and read the fast path once */
{
    if (!c->fp_armed) return;
    c->h.fast_stop(c->h.user);
    c->h.fast_read(c->h.user, &c->res);
    c->fp_armed = 0;
}

static void finish(iperf3_ctx_t *c, iperf3_event_t ev, int reason)
{
    stop_fp(c);
    c->fail_reason = reason;
    c->h.ctrl_close(c->h.user);
    set_state(c, S_IDLE);
    c->h.event(c->h.user, ev);
}

static void fail(iperf3_ctx_t *c, int reason)
{
    finish(c, reason == IPERF3_FAIL_LOCAL_CANCEL ? IPERF3_EV_JOB_CANCELLED : IPERF3_EV_JOB_FAILED, reason);
}

static void server_refuse(iperf3_ctx_t *c, int reason)
{
    uint8_t m[9];
    m[0] = (uint8_t)(int8_t)IPERF3_SERVER_ERROR;
    put_be32(&m[1], (uint32_t)IPERF3_IE_UNSUPPORTED);
    put_be32(&m[5], 0);
    (void)send_bytes(c, m, sizeof m);
    fail(c, reason);
}

/* ------------------------------------------------------------------ parameters */
static int parse_params(iperf3_ctx_t *c, const char *js)
{
    uint64_t v;
    int32_t  i;
    iperf3_params_t *p = &c->prm;
    memset(p, 0, sizeof *p);

    /* A stock server picks the protocol from the PRESENCE of "tcp"/"udp"/"sctp" and
     * defaults to TCP. "sctp":true used to fall through to TCP here. VERIFY against
     * get_parameters() of the pinned version. test_iperf3.c I5. */
    if (json_val(js, "sctp")) return -1;
    p->udp     = (uint8_t)json_bool(js, "udp", 0);
    if (!p->udp && !json_bool(js, "tcp", 1)) return -1;           /* "tcp":false and no udp */
    p->reverse = (uint8_t)json_bool(js, "reverse", 0);
    p->udp_counters_64bit = (uint8_t)json_bool(js, "udp_counters_64bit", 0);
    if (json_bool(js, "bidirectional", 0)) return -1;              /* optional profile, not built */
    if (json_i32(js, "parallel", &i) && i != 1) return -1;         /* -P 1 only */
    if (json_u64(js, "num", &v) && v != 0) return -1;              /* -n not supported */
    if (json_u64(js, "blockcount", &v) && v != 0) return -1;       /* -k not supported */
    if (json_u64(js, "omit", &v) && v != 0) return -1;             /* -O not supported */
    if (json_val(js, "authtoken")) return -1;                      /* auth not built */
    if (!json_u64(js, "time", &v) || v == 0 || v > IPERF3_MAX_TIME_S) return -1;
    p->time_s = (uint32_t)v;
    /* range-check before narrowing: "len":4294967312 used to become 16 and pass */
    if (json_u64(js, "len", &v)) { if (v > 0xFFFFFFFFull) return -1; p->len = (uint32_t)v; }
    if (p->udp && (p->len < IPERF3_UDP_LEN_MIN || p->len > IPERF3_UDP_LEN_MAX)) return -1;
    if (json_u64(js, "bandwidth", &v)) p->bandwidth_bps = v;
    if (json_u64(js, "MSS", &v)) { if (v > 0xFFFFu) return -1; p->mss = (uint32_t)v; }
    json_str(js, "client_version", p->client_version, sizeof p->client_version);
    return 0;
}

static size_t build_params(iperf3_ctx_t *c, char *out, size_t cap)
{
    jb_t b = { out, 0, cap, 0 };
    const iperf3_params_t *p = &c->prm;
    jb_raw(&b, "{");
    jb_key(&b, p->udp ? "udp" : "tcp", 1); jb_raw(&b, "true");
    jb_key(&b, "omit", 0);      jb_raw(&b, "0");
    jb_key(&b, "time", 0);      jb_u64(&b, p->time_s);
    jb_key(&b, "num", 0);       jb_raw(&b, "0");
    jb_key(&b, "blockcount", 0);jb_raw(&b, "0");
    jb_key(&b, "parallel", 0);  jb_raw(&b, "1");
    if (p->reverse) { jb_key(&b, "reverse", 0); jb_raw(&b, "true"); }
    jb_key(&b, "len", 0);       jb_u64(&b, p->udp ? p->len : 131072u);
    if (p->udp) { jb_key(&b, "bandwidth", 0); jb_u64(&b, p->bandwidth_bps); }
    jb_key(&b, "pacing_timer", 0); jb_raw(&b, "1000");
    jb_key(&b, "client_version", 0); jb_raw(&b, "\"MRV308_Rebuild\"");
    jb_raw(&b, "}");
    return b.bad ? 0 : b.n;
}

/* Our side's results, in the shape iperf3's get_results() expects. */
static size_t build_results(iperf3_ctx_t *c, char *out, size_t cap)
{
    jb_t b = { out, 0, cap, 0 };
    const iperf3_fp_result_t *r = &c->res;
    int we_send = (c->role == IPERF3_ROLE_SERVER) ? c->prm.reverse : !c->prm.reverse;
    int tcp_sender = we_send && !c->prm.udp;
    uint64_t dur_us = r->end_us > r->start_us ? r->end_us - r->start_us : 0;
    uint64_t jitter_ns = ((uint64_t)r->jitter_us_q16 * 1000u) >> 16;
    uint8_t busy = c->h.cpu_busy_pct(c->h.user);

    jb_raw(&b, "{");
    /* cpu_util_* carry the MEASURED GD32 busy percentage (docs/03 §2.10), not host CPU. */
    jb_key(&b, "cpu_util_total", 1);  jb_u64(&b, busy);
    jb_key(&b, "cpu_util_user", 0);   jb_u64(&b, busy);
    jb_key(&b, "cpu_util_system", 0); jb_raw(&b, "0");
    jb_key(&b, "sender_has_retransmits", 0); jb_raw(&b, tcp_sender ? "1" : "0");
    jb_key(&b, "streams", 0); jb_raw(&b, "[{");
    jb_key(&b, "id", 1);          jb_raw(&b, "1");
    jb_key(&b, "bytes", 0);       jb_u64(&b, r->payload_bytes);
    jb_key(&b, "retransmits", 0); jb_i32(&b, tcp_sender ? (int32_t)r->retransmits : -1);
    jb_key(&b, "jitter", 0);      jb_frac(&b, jitter_ns / 1000000000u, (uint32_t)(jitter_ns % 1000000000u), 9);
    /* UDP receiver semantics mirror iperf3: packets = highest sequence seen (received + lost),
     * errors = lost. VERIFY against iperf_udp_recv() of the pinned version. */
    jb_key(&b, "errors", 0);      jb_u64(&b, we_send ? 0 : r->lost);
    jb_key(&b, "omitted_errors", 0); jb_raw(&b, "0");
    jb_key(&b, "packets", 0);     jb_u64(&b, we_send ? r->packets : (uint64_t)r->packets + r->lost);
    jb_key(&b, "omitted_packets", 0); jb_raw(&b, "0");
    jb_key(&b, "start_time", 0);  jb_raw(&b, "0");
    jb_key(&b, "end_time", 0);    jb_frac(&b, dur_us / 1000000u, (uint32_t)(dur_us % 1000000u), 6);
    jb_raw(&b, "}]}");
    return b.bad ? 0 : b.n;
}

static int send_json(iperf3_ctx_t *c, const char *js, size_t n)
{
    uint8_t len[4];
    if (n == 0) return -1;
    put_be32(len, (uint32_t)n);
    if (send_bytes(c, len, 4) < 0) return -1;
    return send_bytes(c, (const uint8_t *)js, n);
}

static void parse_peer_results(iperf3_ctx_t *c, const char *js)
{
    const char *s = json_val(js, "streams");     /* first stream only (-P 1) */
    uint64_t v;
    c->peer_bytes = 0; c->peer_retransmits = -1;
    if (!s) return;
    if (json_u64(s, "bytes", &v)) c->peer_bytes = v;
    (void)json_i32(s, "retransmits", &c->peer_retransmits);
}

/* ------------------------------------------------------------------ test start */
static iperf3_fp_mode_t fp_mode(const iperf3_ctx_t *c)
{
    int we_send = (c->role == IPERF3_ROLE_SERVER) ? c->prm.reverse : !c->prm.reverse;
    if (c->prm.udp) return we_send ? IPERF3_FP_UDP_SOURCE : IPERF3_FP_UDP_SINK;
    return we_send ? IPERF3_FP_TCP_SOURCE : IPERF3_FP_TCP_SINK;
}

static int arm(iperf3_ctx_t *c)
{
    if (c->h.fast_arm(c->h.user, fp_mode(c), &c->prm, c->peer_ip,
                      c->prm.udp ? c->peer_data_port : 0, c->local_port) < 0)
        return -1;
    c->fp_armed = 1;
    return 0;
}

static void server_start_test(iperf3_ctx_t *c)
{
    if (arm(c) < 0) { server_refuse(c, IPERF3_FAIL_FASTPATH); return; }
    if (send_state(c, IPERF3_TEST_START) < 0 || send_state(c, IPERF3_TEST_RUNNING) < 0) {
        fail(c, IPERF3_FAIL_PROTOCOL); return;
    }
    c->run_start_ms = c->h.now_ms(c->h.user);
    set_state(c, S_RUNNING);
    c->h.event(c->h.user, IPERF3_EV_JOB_RUNNING);
}

/* ------------------------------------------------------------------ public API */
void iperf3_init(iperf3_ctx_t *c, const iperf3_hooks_t *h)
{
    memset(c, 0, sizeof *c);
    c->h = *h;
    c->st = S_IDLE;
}

int iperf3_busy(const iperf3_ctx_t *c) { return c->st != S_IDLE; }

void iperf3_on_ctrl_accept(iperf3_ctx_t *c, uint32_t peer_ip, int other_job_running)
{
    if (c->st != S_IDLE || other_job_running) {
        /* Same behaviour as a busy stock server (TEST-07, WEB-06). The caller closes
         * this extra connection after the byte is sent; the running job is untouched. */
        uint8_t b = (uint8_t)(int8_t)IPERF3_ACCESS_DENIED;
        (void)c->h.ctrl_send(c->h.user, &b, 1);
        c->h.event(c->h.user, IPERF3_EV_REFUSED_BUSY);
        return;
    }
    c->role = IPERF3_ROLE_SERVER;
    c->peer_ip = peer_ip;
    c->peer_data_port = 0;
    c->local_port = IPERF3_DEFAULT_PORT;
    c->fp_armed = 0;
    c->phase = 0;
    c->need = IPERF3_COOKIE_SIZE; c->have = 0;
    memset(&c->res, 0, sizeof c->res);
    memset(&c->prm, 0, sizeof c->prm);
    c->peer_bytes = 0; c->peer_retransmits = -1; c->fail_reason = IPERF3_FAIL_NONE;  /* no stale values */
    set_state(c, S_SRV_COOKIE);
}

void iperf3_on_data_accept(iperf3_ctx_t *c, uint32_t peer_ip)
{
    if (c->st != S_SRV_WAIT_STREAM || c->prm.udp || peer_ip != c->peer_ip) return; /* caller aborts it */
    c->need = IPERF3_COOKIE_SIZE; c->have = 0;
    set_state(c, S_SRV_DATA_COOKIE);
}

void iperf3_on_data_bytes(iperf3_ctx_t *c, const uint8_t *p, size_t n)
{
    size_t i;
    if (c->st != S_SRV_DATA_COOKIE) return;
    for (i = 0; i < n && c->have < c->need; i++, c->have++)
        if (p[i] != c->cookie[c->have]) { server_refuse(c, IPERF3_FAIL_COOKIE); return; }
    if (c->have == c->need) server_start_test(c);
}

void iperf3_on_udp(iperf3_ctx_t *c, uint32_t peer_ip, uint16_t peer_port, uint16_t local_port,
                   const uint8_t *p, size_t n)
{
    if (n != 4) return;
    if (c->role == IPERF3_ROLE_SERVER && c->st == S_SRV_WAIT_STREAM && c->prm.udp && peer_ip == c->peer_ip) {
        /* The client writes its connect message in its host byte order and accepts the
         * reply in its host byte order, so the byte order of what arrived tells which
         * reply to send. Current: UDP_CONNECT_MSG 0x36373839 -> UDP_CONNECT_REPLY
         * 0x39383736 ("9876" -> "6789" from an x86 client). Legacy clients send
         * 123456789 and expect 987654321; reversing those bytes would answer garbage.
         * Anything else from the peer is not a connect message and is ignored.
         * VERIFY all four against iperf_udp.h / iperf_udp_accept() of the pinned version.
         * test_iperf3.c I8. */
        static const uint8_t msg[4][4] = {
            { '9', '8', '7', '6' }, { '6', '7', '8', '9' },          /* current, LE / BE client */
            { 0x15, 0xCD, 0x5B, 0x07 }, { 0x07, 0x5B, 0xCD, 0x15 }   /* legacy 123456789 LE / BE */
        };
        static const uint8_t rep[4][4] = {
            { '6', '7', '8', '9' }, { '9', '8', '7', '6' },
            { 0xB1, 0x68, 0xDE, 0x3A }, { 0x3A, 0xDE, 0x68, 0xB1 }   /* legacy 987654321 LE / BE */
        };
        int k;
        for (k = 0; k < 4 && memcmp(p, msg[k], 4) != 0; k++) { }
        if (k == 4) return;
        c->peer_data_port = peer_port;
        c->local_port = local_port;
        if (c->h.udp_send(c->h.user, peer_ip, peer_port, local_port, rep[k], 4) < 0) {
            server_refuse(c, IPERF3_FAIL_PROTOCOL); return;
        }
        server_start_test(c);
    } else if (c->role == IPERF3_ROLE_CLIENT && c->st == S_CLI_UDP_WAIT_REPLY && peer_ip == c->peer_ip) {
        /* expect the reply in "network = little-endian host" form, i.e. "6789", or the
         * legacy 987654321 value; accept both. */
        static const uint8_t ok1[4] = { '6', '7', '8', '9' };
        static const uint8_t ok2[4] = { 0xB1, 0x68, 0xDE, 0x3A };   /* 987654321 LE */
        if (memcmp(p, ok1, 4) != 0 && memcmp(p, ok2, 4) != 0) { fail(c, IPERF3_FAIL_PROTOCOL); return; }
        c->peer_data_port = peer_port;
        set_state(c, S_CLI_WAIT_STATE);
    }
}

int iperf3_client_start(iperf3_ctx_t *c, uint32_t peer_ip, uint16_t port, const iperf3_params_t *p)
{
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz234567";
    int i;
    if (c->st != S_IDLE) return -1;
    if (p->time_s == 0 || p->time_s > IPERF3_MAX_TIME_S) return -1;
    if (p->udp && (p->len < IPERF3_UDP_LEN_MIN || p->len > IPERF3_UDP_LEN_MAX)) return -1;
    c->role = IPERF3_ROLE_CLIENT;
    c->prm = *p;
    c->peer_ip = peer_ip;
    c->peer_data_port = port;
    c->local_port = (uint16_t)(49152u + (c->h.random32(c->h.user) & 0x3FFFu));
    for (i = 0; i < IPERF3_COOKIE_SIZE - 1; i++)
        c->cookie[i] = (uint8_t)alphabet[c->h.random32(c->h.user) & 31u];
    c->cookie[IPERF3_COOKIE_SIZE - 1] = 0;
    c->fp_armed = 0;
    c->phase = 0;
    memset(&c->res, 0, sizeof c->res);
    c->peer_bytes = 0; c->peer_retransmits = -1; c->fail_reason = IPERF3_FAIL_NONE;
    if (c->h.ctrl_connect(c->h.user, peer_ip, port) < 0) return -1;
    set_state(c, S_CLI_CONNECTING);
    c->h.event(c->h.user, IPERF3_EV_JOB_START);
    return 0;
}

void iperf3_on_ctrl_connected(iperf3_ctx_t *c)
{
    if (c->st != S_CLI_CONNECTING) return;
    if (send_bytes(c, c->cookie, IPERF3_COOKIE_SIZE) < 0) { fail(c, IPERF3_FAIL_PROTOCOL); return; }
    set_state(c, S_CLI_WAIT_STATE);
}

/* Client message order. Each server message is accepted only right after its
 * predecessor; out of order -> PROTOCOL. Before this check a DISPLAY_RESULTS with no
 * EXCHANGE_RESULTS ended the job as DONE with no results, and an EXCHANGE_RESULTS
 * while the fast path ran sent all-zero results. test_iperf3.c I12. */
enum { PH_NONE = 0, PH_PARAMS, PH_STREAMS, PH_START, PH_RUNNING, PH_EXCHANGE, PH_RESULTS };

void iperf3_on_data_connected(iperf3_ctx_t *c)
{
    /* only the one TCP data connection asked for by CREATE_STREAMS */
    if (c->role != IPERF3_ROLE_CLIENT || c->st == S_IDLE || c->prm.udp || c->phase != PH_STREAMS) return;
    if (c->h.data_send(c->h.user, c->cookie, IPERF3_COOKIE_SIZE) < 0) fail(c, IPERF3_FAIL_PROTOCOL);
}

static int client_in_order(const iperf3_ctx_t *c, int8_t s)
{
    switch (s) {
    case IPERF3_PARAM_EXCHANGE:   return c->phase == PH_NONE;
    case IPERF3_CREATE_STREAMS:   return c->phase == PH_PARAMS;
    case IPERF3_TEST_START:       return c->phase == PH_STREAMS;
    case IPERF3_TEST_RUNNING:     return c->phase == PH_START && c->fp_armed;
    case IPERF3_EXCHANGE_RESULTS: return c->phase == PH_RUNNING;   /* after our TEST_END, or the server ended it */
    case IPERF3_DISPLAY_RESULTS:  return c->phase == PH_RESULTS;
    default:                      return 1;                        /* errors and terminate: any time */
    }
}

static void client_state_byte(iperf3_ctx_t *c, int8_t s)
{
    char *js = (char *)c->buf;
    size_t n;
    if (!client_in_order(c, s)) { fail(c, IPERF3_FAIL_PROTOCOL); return; }
    switch (s) {
    case IPERF3_PARAM_EXCHANGE:
        c->phase = PH_PARAMS;
        n = build_params(c, js, sizeof c->buf);
        if (send_json(c, js, n) < 0) fail(c, IPERF3_FAIL_PROTOCOL);
        break;
    case IPERF3_CREATE_STREAMS:
        c->phase = PH_STREAMS;
        if (c->prm.udp) {
            static const uint8_t msg[4] = { '9', '8', '7', '6' };   /* 0x36373839 as an x86 client writes it */
            if (c->h.udp_send(c->h.user, c->peer_ip, c->peer_data_port, c->local_port, msg, 4) < 0)
                fail(c, IPERF3_FAIL_PROTOCOL);
            else set_state(c, S_CLI_UDP_WAIT_REPLY);
        } else if (c->h.data_connect(c->h.user, c->peer_ip, c->peer_data_port) < 0) {
            fail(c, IPERF3_FAIL_PROTOCOL);
        }
        break;
    case IPERF3_TEST_START:
        c->phase = PH_START;
        if (arm(c) < 0) fail(c, IPERF3_FAIL_FASTPATH);
        break;
    case IPERF3_TEST_RUNNING:
        c->phase = PH_RUNNING;
        c->run_start_ms = c->h.now_ms(c->h.user);
        set_state(c, S_RUNNING);
        c->h.event(c->h.user, IPERF3_EV_JOB_RUNNING);
        break;
    case IPERF3_EXCHANGE_RESULTS:
        c->phase = PH_EXCHANGE;
        stop_fp(c);                          /* server ended the test first: read the counters now */
        n = build_results(c, js, sizeof c->buf);
        if (send_json(c, js, n) < 0) { fail(c, IPERF3_FAIL_PROTOCOL); break; }
        c->need = 4; c->have = 0;
        set_state(c, S_CLI_RESULT_LEN);
        break;
    case IPERF3_DISPLAY_RESULTS:
        (void)send_state(c, IPERF3_IPERF_DONE);
        finish(c, IPERF3_EV_JOB_DONE, IPERF3_FAIL_NONE);
        break;
    case IPERF3_ACCESS_DENIED:
        fail(c, IPERF3_FAIL_ACCESS_DENIED);
        break;
    case IPERF3_SERVER_ERROR:
        c->need = 8; c->have = 0;
        set_state(c, S_CLI_ERR_CODES);
        break;
    case IPERF3_SERVER_TERMINATE:
        fail(c, IPERF3_FAIL_PEER_TERMINATED);
        break;
    default:
        fail(c, IPERF3_FAIL_PROTOCOL);
        break;
    }
}

static void server_state_byte(iperf3_ctx_t *c, int8_t s)
{
    if (s == IPERF3_CLIENT_TERMINATE) { fail(c, IPERF3_FAIL_PEER_TERMINATED); return; }
    if (c->st == S_RUNNING && s == IPERF3_TEST_END) {
        stop_fp(c);
        if (send_state(c, IPERF3_EXCHANGE_RESULTS) < 0) { fail(c, IPERF3_FAIL_PROTOCOL); return; }
        c->need = 4; c->have = 0;
        set_state(c, S_SRV_RESULT_LEN);
        return;
    }
    if (c->st == S_SRV_WAIT_DONE && s == IPERF3_IPERF_DONE) {
        finish(c, IPERF3_EV_JOB_DONE, IPERF3_FAIL_NONE);
        return;
    }
    fail(c, IPERF3_FAIL_PROTOCOL);
}

void iperf3_on_ctrl_bytes(iperf3_ctx_t *c, const uint8_t *p, size_t n)
{
    char *js = (char *)c->buf;
    size_t i = 0, k;
    while (i < n && c->st != S_IDLE) {
        switch (c->st) {
        /* --- fixed-size or length-prefixed reads --- */
        case S_SRV_COOKIE: case S_SRV_PARAM_LEN: case S_SRV_PARAM:
        case S_SRV_RESULT_LEN: case S_SRV_RESULT:
        case S_CLI_RESULT_LEN: case S_CLI_RESULT: case S_CLI_ERR_CODES:
            k = c->need - c->have;
            if (k > n - i) k = n - i;
            memcpy(&c->buf[c->have], &p[i], k);
            c->have += (uint32_t)k; i += k;
            if (c->have < c->need) break;
            switch (c->st) {
            case S_SRV_COOKIE:
                memcpy(c->cookie, c->buf, IPERF3_COOKIE_SIZE);
                if (send_state(c, IPERF3_PARAM_EXCHANGE) < 0) { fail(c, IPERF3_FAIL_PROTOCOL); return; }
                c->need = 4; c->have = 0; set_state(c, S_SRV_PARAM_LEN);
                break;
            case S_SRV_PARAM_LEN: case S_SRV_RESULT_LEN: case S_CLI_RESULT_LEN: {
                uint32_t len = get_be32(c->buf);
                if (len == 0 || len > IPERF3_JSON_MAX) {
                    if (c->role == IPERF3_ROLE_SERVER) server_refuse(c, IPERF3_FAIL_PROTOCOL);
                    else fail(c, IPERF3_FAIL_PROTOCOL);
                    return;
                }
                c->need = len; c->have = 0;
                set_state(c, c->st == S_SRV_PARAM_LEN ? S_SRV_PARAM :
                             c->st == S_SRV_RESULT_LEN ? S_SRV_RESULT : S_CLI_RESULT);
                break;
            }
            case S_SRV_PARAM:
                c->buf[c->have] = 0;
                if (parse_params(c, js) < 0) { server_refuse(c, IPERF3_FAIL_UNSUPPORTED); return; }
                c->h.event(c->h.user, IPERF3_EV_JOB_START);
                if (send_state(c, IPERF3_CREATE_STREAMS) < 0) { fail(c, IPERF3_FAIL_PROTOCOL); return; }
                set_state(c, S_SRV_WAIT_STREAM);
                break;
            case S_SRV_RESULT:
                c->buf[c->have] = 0;
                parse_peer_results(c, js);
                k = build_results(c, js, sizeof c->buf);
                if (send_json(c, js, k) < 0 || send_state(c, IPERF3_DISPLAY_RESULTS) < 0) {
                    fail(c, IPERF3_FAIL_PROTOCOL); return;
                }
                set_state(c, S_SRV_WAIT_DONE);
                break;
            case S_CLI_RESULT:
                c->buf[c->have] = 0;
                parse_peer_results(c, js);
                c->phase = PH_RESULTS;
                set_state(c, S_CLI_WAIT_STATE);     /* DISPLAY_RESULTS follows */
                break;
            case S_CLI_ERR_CODES:
                fail(c, IPERF3_FAIL_SERVER_ERROR);
                return;
            default: break;
            }
            break;
        /* --- single state bytes --- */
        case S_SRV_WAIT_STREAM: case S_SRV_DATA_COOKIE: case S_RUNNING: case S_SRV_WAIT_DONE:
        case S_CLI_WAIT_STATE: case S_CLI_UDP_WAIT_REPLY:
            if (c->role == IPERF3_ROLE_SERVER) server_state_byte(c, (int8_t)p[i]);
            else client_state_byte(c, (int8_t)p[i]);
            i++;
            break;
        default:
            fail(c, IPERF3_FAIL_PROTOCOL);
            return;
        }
    }
}

void iperf3_on_ctrl_closed(iperf3_ctx_t *c)
{
    if (c->st != S_IDLE) fail(c, IPERF3_FAIL_PEER_CLOSED);
}

void iperf3_cancel(iperf3_ctx_t *c)
{
    if (c->st == S_IDLE) return;
    if (c->role == IPERF3_ROLE_SERVER) (void)send_state(c, IPERF3_SERVER_TERMINATE);
    else if (c->st != S_CLI_CONNECTING) (void)send_state(c, IPERF3_CLIENT_TERMINATE);  /* nothing to send on */
    fail(c, IPERF3_FAIL_LOCAL_CANCEL);
}

void iperf3_poll(iperf3_ctx_t *c)
{
    uint32_t now = c->h.now_ms(c->h.user);
    if (c->st == S_IDLE) return;
    if (c->st == S_RUNNING) {
        uint32_t ran = now - c->run_start_ms;
        if (c->role == IPERF3_ROLE_CLIENT && ran >= c->prm.time_s * 1000u) {
            /* the client decides the end of the test */
            stop_fp(c);
            if (send_state(c, IPERF3_TEST_END) < 0) { fail(c, IPERF3_FAIL_PROTOCOL); return; }
            set_state(c, S_CLI_WAIT_STATE);
        } else if (ran > c->prm.time_s * 1000u + IPERF3_STATE_TIMEOUT_MS) {
            fail(c, IPERF3_FAIL_TIMEOUT);    /* server: client never sent TEST_END */
        }
        return;
    }
    if (now - c->state_since_ms > IPERF3_STATE_TIMEOUT_MS) fail(c, IPERF3_FAIL_TIMEOUT);
}
