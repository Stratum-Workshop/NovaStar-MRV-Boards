/* MRV308_Rebuild - host unit tests for fw/http.c and fw/jsonw.c (WEB-01..06, test W-6).
 * STATUS: written offline 2026-12-04, not compiled, not run. Plain C99:
 *   gcc -std=c99 -Wall -Wextra -O1 -I.. test_http.c ../http.c ../jsonw.c -o test_http
 *
 * http.c runs unchanged. http_poll() is driven through a model of the FPGA TCP slots: each
 * slot has a 512 B RX ring (the peer's further bytes wait behind the window), a TX ring whose
 * free space per poll the test sets (0 = a peer that stopped reading), and the CLOSE / ABORT /
 * ACKEV commands. One poll = 1 ms of hal_ms(). The telemetry and job renderers, the job
 * starters and the external Flash (PART_WEB) are stubs that record what http.c asked for.
 * Every response is parsed: status line, exact Content-Length framing, and for JSON a full
 * syntax check of the body.
 *
 *  H1  JSON writer: commas after scalar, array and object values, nesting, escaping
 *  H2  GET /api/s: exact framing, keep-alive, a second request on the same connection
 *  H3  routing and query values: journal paging clamp, rec / ivl, longest UI-style path,
 *      404 / 405, query numbers never wrap
 *  H4  request line: 63 chars accepted, 64 -> 414, W-6 100-char path -> 414 (not 400),
 *      48-char path -> 414, missing version -> 400, leading blank lines, bare LF
 *  H5  head: 40 lines ok / 41 -> 431, 4096 bytes ok / 4097 -> 431, W-6 64 KiB head -> 431,
 *      a 300-character header line is accepted
 *  H6  Content-Length: 256 ok, 257 / 1000 -> 413, 4294967297 -> 413 (no wrap to 1),
 *      "abc" / "-1" / "5, 5" / duplicate -> 400, Transfer-Encoding -> 400
 *  H7  request deadline: slowloris 1 byte/s -> 408 and close at 10 s; trickled body -> 408;
 *      a silent connection is left to the TCP engine
 *  H8  POST /api/job ping: every field, defaults, whitespace; body in the head segment,
 *      separate, or byte by byte
 *  H9  POST /api/job iperf3: every field, TCP / UDP defaults, 64-bit bitrate
 *  H10 invalid job bodies -> 400 and nothing started (bad IPs, 16-bit overflow, negative,
 *      quoted, fraction, unknown proto, non-boolean); busy -> 409
 *  H11 a POST without a body never replays the previous job's body
 *  H12 a string value equal to a key name; cookie "sid" (not "xsid", no overflow)
 *  H13 GET /: fallback page, installed MRW1 image streamed exactly, oversize image -> fallback,
 *      Set-Cookie and the session id reused as the job initiator
 *  H14 /api/meta streamed in small TX windows
 *  H15 shared response buffer: concurrent slots, a peer that stops reading is aborted after
 *      5 s so the others get answers, a trickled POST body does not hold the buffer, RST frees it
 *  H16 connection handling: HTTP/1.0, Connection: close, GET with a body, new connection
 *      mid-request, half-close
 *  H17 render overflow -> 500, connection still usable
 *  H18 the longest response header (fallback page + 10-digit Set-Cookie) fits BODY_OFF */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "http.h"
#include "fpga_link.h"
#include "spiflash.h"
#include "telemetry.h"
#include "jobs.h"
#include "hal.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define BODY_OFF_DOC 224               /* http.c BODY_OFF (docs/03 §3): header must fit below it */
#define BODY_AREA    1176              /* RESP_MAX - BODY_OFF */

/* --------------------------------------------------------------------- clock */
static uint32_t g_ms = 1000;
uint32_t hal_ms(void) { return g_ms; }

/* --------------------------------------------------------------------- TCP slot model */
#define RING 512                       /* RX ring per slot (docs/01 §4) */
#define ST_FIN_WAIT 4                  /* any state other than EST / CLOSE_WAIT */
typedef struct {
    uint8_t  state, flags;
    uint8_t  in[70000];  size_t in_len, in_pos;      /* bytes the peer has sent */
    uint8_t  out[70000]; size_t out_len, out_rd;     /* bytes the board has sent */
    uint16_t tx_room;                                /* TX space offered per poll; 0 = zero window */
    uint16_t rx_now, tx_now;                         /* this poll's rx_avail / tx_free left */
    int      closes, aborts;
    uint32_t t_close;
} peer_t;
static peer_t P[NSLOTS];
static int violations;

size_t netif_rx(unsigned s, uint8_t *buf, size_t n)
{
    peer_t *p;
    if (s >= NSLOTS || n > P[s].rx_now) { violations++; return 0; }
    p = &P[s];
    memcpy(buf, p->in + p->in_pos, n); p->in_pos += n; p->rx_now = (uint16_t)(p->rx_now - n);
    return n;
}
size_t netif_tx(unsigned s, const uint8_t *buf, size_t n)
{
    peer_t *p;
    if (s >= NSLOTS || n > P[s].tx_now || P[s].out_len + n > sizeof P[s].out) { violations++; return 0; }
    p = &P[s];
    memcpy(p->out + p->out_len, buf, n); p->out_len += n; p->tx_now = (uint16_t)(p->tx_now - n);
    return n;
}
void netif_commit(unsigned s) { (void)s; }
int netif_cmd(unsigned s, unsigned code)
{
    if (s >= NSLOTS) { violations++; return -1; }
    if (code == TCP_CMD_ACKEV) P[s].flags = 0;
    else if (code == TCP_CMD_CLOSE) { P[s].closes++; P[s].state = ST_FIN_WAIT; P[s].t_close = g_ms; }
    else if (code == TCP_CMD_ABORT) { P[s].aborts++; P[s].state = TCP_ST_CLOSED; P[s].t_close = g_ms; }
    else violations++;
    return 0;
}

static void poll_once(void)
{
    slot_status_t st[NSLOTS]; unsigned s;
    for (s = 0; s < NSLOTS; s++) {
        peer_t *p = &P[s]; size_t q = p->in_len - p->in_pos;
        p->rx_now = (uint16_t)(q > RING ? RING : q); p->tx_now = p->tx_room;
        st[s].state = p->state; st[s].flags = p->flags; st[s].rx_avail = p->rx_now; st[s].tx_free = p->tx_now;
    }
    http_poll(st);
    g_ms++;
}
static void run(unsigned ms) { while (ms--) poll_once(); }

static void conn(int s)                /* a new connection on slot s */
{
    memset(&P[s], 0, sizeof P[s]);
    P[s].state = TCP_ST_EST; P[s].flags = TCP_F_CONN; P[s].tx_room = 512;
}
static void send_bytes(int s, const void *d, size_t n)
{
    if (P[s].in_len + n > sizeof P[s].in) { violations++; return; }
    memcpy(P[s].in + P[s].in_len, d, n); P[s].in_len += n;
}
static void send_str(int s, const char *t) { send_bytes(s, t, strlen(t)); }

/* --------------------------------------------------------------------- JSON syntax check */
static const char *jv_ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++; return p; }
static int dig(char c) { return c >= '0' && c <= '9'; }
static const char *jv_str(const char *p)
{
    if (*p++ != '"') return NULL;
    while (*p && *p != '"') { if ((unsigned char)*p < 0x20) return NULL; if (*p == '\\') { p++; if (!*p) return NULL; } p++; }
    return *p == '"' ? p + 1 : NULL;
}
static const char *jv_num(const char *p)
{
    if (*p == '-') p++;
    if (!dig(*p)) return NULL;
    while (dig(*p)) p++;
    if (*p == '.') { p++; if (!dig(*p)) return NULL; while (dig(*p)) p++; }
    if (*p == 'e' || *p == 'E') { p++; if (*p == '+' || *p == '-') p++; if (!dig(*p)) return NULL; while (dig(*p)) p++; }
    return p;
}
static const char *jv_val(const char *p, int d)
{
    p = jv_ws(p);
    if (d > 32) return NULL;
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']'; int obj = *p == '{';
        p = jv_ws(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (obj) { p = jv_str(jv_ws(p)); if (!p) return NULL; p = jv_ws(p); if (*p++ != ':') return NULL; }
            p = jv_val(p, d + 1); if (!p) return NULL;
            p = jv_ws(p);
            if (*p == ',') { p++; continue; }
            return *p == close ? p + 1 : NULL;
        }
    }
    if (*p == '"') return jv_str(p);
    if (!strncmp(p, "true", 4) || !strncmp(p, "null", 4)) return p + 4;
    if (!strncmp(p, "false", 5)) return p + 5;
    return jv_num(p);
}
static int json_valid(const char *s) { const char *e = jv_val(s, 0); return e && *jv_ws(e) == 0; }

/* --------------------------------------------------------------------- response parsing */
typedef struct { int code; char head[2048]; char body[70001]; size_t blen; } resp_t;
static resp_t R;
/* next complete response from slot s; 0 = ok, -1 = none (yet), < -1 = malformed */
static int next_resp(int s, resp_t *r)
{
    peer_t *p = &P[s]; const uint8_t *b = p->out + p->out_rd;
    size_t avail = p->out_len - p->out_rd, i, hl = 0; long cl; const char *c;
    for (i = 0; i + 3 < avail; i++) if (!memcmp(b + i, "\r\n\r\n", 4)) { hl = i + 4; break; }
    if (!hl) return -1;
    if (hl >= sizeof r->head) return -2;
    memcpy(r->head, b, hl); r->head[hl] = 0;
    if (sscanf(r->head, "HTTP/1.1 %d", &r->code) != 1) return -3;
    c = strstr(r->head, "\r\nContent-Length: ");
    if (!c) return -4;
    cl = strtol(c + 18, NULL, 10);
    if (cl < 0 || (size_t)cl >= sizeof r->body) return -5;
    if (avail < hl + (size_t)cl) return -1;
    memcpy(r->body, b + hl, (size_t)cl); r->body[cl] = 0; r->blen = (size_t)cl;
    p->out_rd += hl + (size_t)cl;
    return 0;
}
static int has(const char *h) { return strstr(R.head, h) != NULL; }
static int done(int s) { return P[s].out_rd == P[s].out_len; }       /* nothing beyond the parsed responses */
/* send a request, run, parse one response. Returns its status code, or -1. JSON bodies are
 * syntax-checked here, so every test also checks the writer. */
static int req(int s, const char *text, unsigned ms)
{
    int r;
    send_str(s, text); run(ms);
    r = next_resp(s, &R);
    if (r) return -1;
    if (has("Content-Type: application/json")) CHECK(json_valid(R.body), "response body is valid JSON: %.200s", R.body);
    return R.code;
}

/* --------------------------------------------------------------------- stubs: telemetry */
telemetry_t tm;
static unsigned s_pad = 40, renders;
void telemetry_render(jw_t *w, const cal_t *cal, const sntp_t *ntp, const config_t *cfg)
{
    unsigned i; (void)cal; (void)ntp; (void)cfg;
    renders++;
    jw_obj(w); jw_key(w, "n"); jw_u64(w, renders); jw_key(w, "pad"); jw_ch(w, '"');
    for (i = 0; i < s_pad; i++) jw_ch(w, 'a');
    jw_ch(w, '"'); jw_end(w);
}
static int tele_ok(const resp_t *r, unsigned pad)       /* body is {"n":<k>,"pad":"a...a"} */
{
    static char exp[4096]; unsigned long n; size_t k;
    if (strncmp(r->body, "{\"n\":", 5)) return 0;
    n = strtoul(r->body + 5, NULL, 10);
    k = (size_t)snprintf(exp, sizeof exp, "{\"n\":%lu,\"pad\":\"", n);
    memset(exp + k, 'a', pad); memcpy(exp + k + pad, "\"}", 3);
    return r->blen == k + pad + 2 && !strcmp(r->body, exp);
}
void telemetry_render_id(jw_t *w, const config_t *cfg, const cal_t *cal)
{ (void)cfg; (void)cal; jw_obj(w); jw_key(w, "mac"); jw_str(w, "02:98:a6:2a:45:df"); jw_key(w, "boot"); jw_u64(w, 3); jw_end(w); }
void telemetry_render_counters(jw_t *w)
{ jw_obj(w); jw_key(w, "c"); jw_arr(w); jw_sep(w); jw_u64(w, 1); jw_sep(w); jw_u64(w, 2); jw_arr_end(w); jw_key(w, "q"); jw_str(w, "ok"); jw_end(w); }
void telemetry_render_proto(jw_t *w)
{ jw_obj(w); jw_key(w, "icmp_echo_rx"); jw_u64(w, 7); jw_end(w); }
#define B37 "abcdefghijklmnopqrstuvwxyz0123456789-"          /* 37: a skipped 64 B chunk shows */
#define X10(s) s s s s s s s s s s
const char telemetry_meta_json[] = "{\"m\":\"" X10(X10(B37)) "\"}";      /* 3708 B, valid JSON */
/* (the real constant comes from fw/api_meta.inc; telemetry.c is not linked here) */
const unsigned telemetry_meta_len = sizeof telemetry_meta_json - 1;

/* --------------------------------------------------------------------- stubs: jobs */
static int s_busy, s_ping_ret, s_iperf_ret, ping_calls, iperf_calls, started, stops;
static struct { uint32_t target, timeout, init; uint16_t count, size, ivl; } lp;
static struct { uint32_t peer, init; uint16_t port; iperf3_params_t prm; } li;
static uint32_t j_before, j_seq, j_from; static unsigned j_n;
int jobs_busy(void) { return s_busy; }
int jobs_start_ping(uint32_t target, uint16_t count, uint16_t size, uint16_t interval_ms, uint32_t timeout_ms, uint32_t initiator)
{
    ping_calls++;
    lp.target = target; lp.count = count; lp.size = size; lp.ivl = interval_ms; lp.timeout = timeout_ms; lp.init = initiator;
    if (s_ping_ret) return s_ping_ret;
    if (!count || count > 1000 || size > 1024 || interval_ms < 10 || !timeout_ms || timeout_ms > 5000) return -2;  /* jobs.c */
    started++;
    return 0;
}
int jobs_start_iperf_client(uint32_t peer, uint16_t port, const iperf3_params_t *p, uint32_t initiator)
{
    iperf_calls++;
    li.peer = peer; li.port = port; li.prm = *p; li.init = initiator;
    if (s_iperf_ret) return s_iperf_ret;
    started++;
    return 0;
}
void jobs_stop(void) { stops++; }
void jobs_render_current(jw_t *w) { jw_obj(w); jw_key(w, "id"); jw_u64(w, 5); jw_key(w, "state"); jw_str(w, "running"); jw_end(w); }
uint32_t jobs_render_journal(jw_t *w, uint32_t before_seq, unsigned n) { j_before = before_seq; j_n = n; jw_arr(w); jw_arr_end(w); return 77; }
int jobs_render_journal_rec(jw_t *w, uint32_t seq)
{ j_seq = seq; if (seq != 7) return -1; jw_obj(w); jw_key(w, "seq"); jw_u64(w, seq); jw_key(w, "kind"); jw_u64(w, 1); jw_end(w); return 0; }
int jobs_render_journal_ivl(jw_t *w, uint32_t seq, uint32_t from)
{ j_seq = seq; j_from = from; if (seq != 7) return -1; jw_obj(w); jw_key(w, "from"); jw_u64(w, from); jw_key(w, "next"); jw_raw(w, "null"); jw_end(w); return 0; }
void jobs_render_journal_info(jw_t *w) { jw_obj(w); jw_key(w, "slots"); jw_u64(w, 1152); jw_key(w, "policy"); jw_str(w, "oldest"); jw_end(w); }

/* --------------------------------------------------------------------- stub: external Flash */
static uint8_t web[0xA000];            /* PART_WEB, 40 KiB */
static int flash_oob;
int spiflash_read(uint32_t a, void *dst, size_t n)
{
    uint8_t *d = (uint8_t *)dst; size_t i;
    if (a < PART_WEB || a + n > PART_WEB + sizeof web) flash_oob++;
    for (i = 0; i < n; i++, a++) d[i] = (a >= PART_WEB && a < PART_WEB + sizeof web) ? web[a - PART_WEB] : 0xFF;
    return 0;
}
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint8_t web_byte(size_t i) { return (uint8_t)(i * 7u + 3u + (i >> 8)); }
static void install_web(uint32_t len)
{
    size_t i;
    memset(web, 0xFF, sizeof web);
    put32(web, 0x3157524Du); put32(web + 4, len); put32(web + 8, 0x12345678u);   /* "MRW1", len, crc */
    for (i = 0; i < len && 12 + i < sizeof web; i++) web[12 + i] = web_byte(i);
}

/* --------------------------------------------------------------------- setup */
static config_t cfg; static cal_t cal; static sntp_t ntp;
static void fresh(void)                /* all slots closed, http.c state and stubs reset */
{
    int s;
    for (s = 0; s < NSLOTS; s++) { memset(&P[s], 0, sizeof P[s]); P[s].state = TCP_ST_CLOSED; }
    run(2);
    http_init(&cfg, &cal, &ntp);
    s_pad = 40; s_busy = s_ping_ret = s_iperf_ret = 0;
    renders = 0; ping_calls = iperf_calls = started = stops = 0;
    memset(&lp, 0, sizeof lp); memset(&li, 0, sizeof li);
    memset(web, 0xFF, sizeof web);
    tm.c[0].last_raw = 0;
}
static char big[80000];
static const char *ping_body = "{\"kind\":\"ping\",\"target\":\"192.168.1.32\",\"count\":5,\"size\":100,\"interval_ms\":200,\"timeout_ms\":900}";
static int post_job(int s, const char *body, const char *extra_hdr, unsigned ms)   /* one POST /api/job */
{
    char h[512];
    snprintf(h, sizeof h, "POST /api/job HTTP/1.1\r\nHost: b\r\n%sContent-Type: application/json\r\nContent-Length: %u\r\n\r\n",
             extra_hdr ? extra_hdr : "", (unsigned)strlen(body));
    send_str(s, h);
    return req(s, body, ms);
}

/* ===================================================================== tests */
static void h1_jsonw(void)
{
    char b[256]; jw_t w;
    jw_init(&w, b, sizeof b);
    jw_obj(&w);
    jw_key(&w, "a"); jw_u64(&w, 1);
    jw_key(&w, "b"); jw_str(&w, "x\"y\\z\n");
    jw_key(&w, "c"); jw_arr(&w); jw_sep(&w); jw_u64(&w, 1); jw_sep(&w); jw_arr(&w); jw_sep(&w); jw_i64(&w, -3); jw_arr_end(&w); jw_arr_end(&w);
    jw_key(&w, "d"); jw_obj(&w); jw_key(&w, "e"); jw_raw(&w, "null"); jw_key(&w, "f"); jw_fix(&w, -150, 2); jw_end(&w);
    jw_key(&w, "g"); jw_ip(&w, 0xC0A80120u);
    jw_end(&w);
    CHECK(!strcmp(b, "{\"a\":1,\"b\":\"x\\\"y\\\\z?\",\"c\":[1,[-3]],\"d\":{\"e\":null,\"f\":-1.50},\"g\":\"192.168.1.32\"}"),
          "H1 writer output: %s", b);
    CHECK(json_valid(b) && !w.bad, "H1 writer output is valid JSON");
    jw_init(&w, b, 8); jw_raw(&w, "0123456789");
    CHECK(w.bad && strlen(b) == 7, "H1 overflow flagged, buffer still terminated");
    CHECK(!json_valid("{\"a\":1\"b\":2}") && !json_valid("{\"a\":1,}") && json_valid("[]"), "H1 checker rejects a missing comma");
}

static void h2_basic(void)
{
    fresh(); conn(0);
    CHECK(req(0, "GET /api/s HTTP/1.1\r\nHost: b\r\nAccept: */*\r\n\r\n", 5) == 200, "H2 GET /api/s -> 200");
    CHECK(!strncmp(R.head, "HTTP/1.1 200 OK\r\n", 17), "H2 status line");
    CHECK(has("Content-Type: application/json\r\n") && has("Cache-Control: no-store\r\n") && has("Connection: keep-alive\r\n"), "H2 headers");
    CHECK(tele_ok(&R, 40), "H2 body exactly as rendered: %s", R.body);
    CHECK(done(0) && P[0].closes == 0, "H2 nothing extra sent, connection kept");
    CHECK(req(0, "GET /api/s HTTP/1.1\r\nHost: b\r\n\r\n", 5) == 200 && tele_ok(&R, 40), "H2 second request on the same connection");
    CHECK(violations == 0 && flash_oob == 0, "H2 ring rules kept");
}

static void h3_routes(void)
{
    struct { const char *path; int code; } t[] = {
        { "/api/id", 200 }, { "/api/ctr", 200 }, { "/api/job", 200 }, { "/api/journal/info", 200 },
        { "/api/s?x=1", 200 }, { "/api/sx", 404 }, { "/api/s/", 404 }, { "/nope", 404 }, { "/api/journal/", 404 },
    };
    unsigned i; char q[128];
    fresh(); conn(0);
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        snprintf(q, sizeof q, "GET %s HTTP/1.1\r\n\r\n", t[i].path);
        CHECK(req(0, q, 5) == t[i].code, "H3 GET %s -> %d (got %d)", t[i].path, t[i].code, R.code);
    }
    CHECK(req(0, "GET /api/journal?before=50&n=99 HTTP/1.1\r\n\r\n", 5) == 200 && j_before == 50 && j_n == 6
          && !strcmp(R.body, "{\"items\":[],\"next\":77}"), "H3 journal page: before 50, n clamped to 6: %s", R.body);
    CHECK(req(0, "GET /api/journal HTTP/1.1\r\n\r\n", 5) == 200 && j_before == 0 && j_n == 6, "H3 journal defaults");
    CHECK(req(0, "GET /api/journal?n=2 HTTP/1.1\r\n\r\n", 5) == 200 && j_n == 2, "H3 n=2");
    CHECK(req(0, "GET /api/journal?n=abc HTTP/1.1\r\n\r\n", 5) == 200 && j_n == 6, "H3 invalid n -> default");
    CHECK(req(0, "GET /api/journal/rec?seq=7 HTTP/1.1\r\n\r\n", 5) == 200 && j_seq == 7, "H3 rec seq=7");
    CHECK(req(0, "GET /api/journal/rec?seq=8 HTTP/1.1\r\n\r\n", 5) == 404 && !strcmp(R.body, "{\"error\":\"no such job summary\"}"), "H3 rec seq=8 -> 404");
    CHECK(req(0, "GET /api/journal/rec?seq=99999999999 HTTP/1.1\r\n\r\n", 5) == 404 && j_seq == 0,
          "H3 seq beyond 32 bits is invalid, not wrapped to 1215752191 (got %u)", (unsigned)j_seq);
    CHECK(req(0, "GET /api/journal/ivl?seq=7&from=40 HTTP/1.1\r\n\r\n", 5) == 200 && j_seq == 7 && j_from == 40, "H3 ivl seq, from");
    CHECK(req(0, "GET /api/journal/ivl?seq=4294967295&from=4294967295 HTTP/1.1\r\n\r\n", 5) == 404
          && j_seq == 4294967295u && j_from == 4294967295u, "H3 longest path (47 chars) parsed exactly");
    CHECK(req(0, "HEAD /api/s HTTP/1.1\r\n\r\n", 5) == 405 && req(0, "DELETE /api/job HTTP/1.1\r\n\r\n", 5) == 405, "H3 HEAD, DELETE -> 405");
    CHECK(req(0, "POST /api/s HTTP/1.1\r\nContent-Length: 0\r\n\r\n", 5) == 404, "H3 POST to a GET path -> 404");
    CHECK(req(0, "POST /api/job/stop HTTP/1.1\r\nContent-Length: 0\r\n\r\n", 5) == 200 && stops == 1 && !strcmp(R.body, "{\"ok\":true}"), "H3 stop");
    CHECK(P[0].closes == 0 && done(0) && violations == 0, "H3 one keep-alive connection served all of them");
}

static void h4_request_line(void)
{
    char q[256];
    fresh();
    conn(0); snprintf(q, sizeof q, "DELETE /%.46s HTTP/1.1\r\n\r\n", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    CHECK(strlen(q) - 4 == 63 && req(0, q, 5) == 405, "H4 63-character request line accepted (405 for DELETE, not 414)");
    conn(0); snprintf(q, sizeof q, "OPTIONS /%.46s HTTP/1.1\r\n\r\n", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    CHECK(strlen(q) - 4 == 64 && req(0, q, 5) == 414 && has("Connection: close"), "H4 64 characters -> 414");
    run(2); CHECK(P[0].closes == 1, "H4 closed after 414");
    conn(0); memset(big, 0, sizeof big); strcpy(big, "GET /"); memset(big + 5, 'a', 100); strcat(big, " HTTP/1.1\r\nHost: b\r\n\r\n");
    CHECK(req(0, big, 5) == 414, "H4 W-6 long_request_line -> 414, not 400 (got %d)", R.code);
    conn(0); snprintf(q, sizeof q, "GET /%.47s HTTP/1.1\r\n\r\n", "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    CHECK(req(0, q, 5) == 414, "H4 48-character path does not fit the path buffer -> 414");
    conn(0); CHECK(req(0, "GET /api/s\r\n\r\n", 5) == 400 && has("Connection: close"), "H4 no version -> 400");
    conn(0); CHECK(req(0, "GET\r\n\r\n", 5) == 400, "H4 method only -> 400");
    conn(0); CHECK(req(0, "\r\n\r\nGET /api/s HTTP/1.1\r\n\r\n", 5) == 200, "H4 leading blank lines ignored");
    conn(0); CHECK(req(0, "GET /api/s HTTP/1.1\nHost: b\n\n", 5) == 200, "H4 bare LF line ends");
    CHECK(violations == 0, "H4 ring rules kept");
}

/* request line + nh header lines + blank line, exactly total bytes (each header >= 10 B) */
static size_t head_of(char *b, int nh, size_t total)
{
    size_t n = (size_t)sprintf(b, "GET /api/s HTTP/1.1\r\n"), rest = total - n - 2; int i;
    for (i = 0; i < nh; i++) {
        size_t L = rest / (size_t)(nh - i);
        n += (size_t)sprintf(b + n, "X-%03d: ", i); memset(b + n, 'z', L - 9); n += L - 9; memcpy(b + n, "\r\n", 2); n += 2;
        rest -= L;
    }
    memcpy(b + n, "\r\n", 3); n += 2;
    return n;
}
static void h5_head(void)
{
    int i; size_t n;
    fresh();
    conn(0); n = head_of(big, 39, 21 + 39 * 20 + 2);
    CHECK(n == 803 && req(0, big, 5) == 200, "H5 40 lines (request + 39 headers) accepted");
    conn(0); head_of(big, 40, 21 + 40 * 20 + 2);
    CHECK(req(0, big, 5) == 431 && has("Connection: close"), "H5 41 lines -> 431");
    conn(0); n = head_of(big, 20, 4096);
    CHECK(n == 4096 && req(0, big, 20) == 200, "H5 4096-byte head accepted");
    conn(0); n = head_of(big, 20, 4097);
    CHECK(n == 4097 && req(0, big, 20) == 431, "H5 4097-byte head -> 431");
    conn(0); n = (size_t)sprintf(big, "GET /api/s HTTP/1.1\r\nHost: b\r\n");
    for (i = 0; i < 64; i++) { n += (size_t)sprintf(big + n, "X-Pad-%d: ", i); memset(big + n, 'z', 1000); n += 1000; memcpy(big + n, "\r\n", 2); n += 2; }
    strcpy(big + n, "\r\n");
    CHECK(req(0, big, 400) == 431 && has("Connection: close"), "H5 W-6 head_64k -> 431 (got %d)", R.code);
    run(2); CHECK(P[0].closes == 1, "H5 closed after 431");
    conn(0); strcpy(big, "GET /api/s HTTP/1.1\r\nUser-Agent: "); n = strlen(big); memset(big + n, 'u', 300); big[n + 300] = 0;
    strcat(big, "\r\nAccept: */*\r\n\r\n");
    CHECK(req(0, big, 5) == 200, "H5 a 300-character header line is accepted (truncated, not refused)");
    CHECK(violations == 0, "H5 ring rules kept");
}

static void h6_content_length(void)
{
    static const char *bad400[] = { "Content-Length: abc\r\n", "Content-Length: -1\r\n", "Content-Length: 5, 5\r\n",
        "Content-Length: 5\r\nContent-Length: 5\r\n", "Transfer-Encoding: chunked\r\n", "Content-Length:\r\n" };
    char body[300], h[256]; unsigned i; int st0;
    fresh();
    memset(body, ' ', sizeof body); memcpy(body, "{\"kind\":\"ping\",\"target\":\"10.0.0.2\"", 34);
    body[255] = '}'; body[256] = 0;
    conn(0); CHECK(post_job(0, body, NULL, 5) == 200 && started == 1, "H6 256-byte body accepted");
    body[255] = ' '; body[256] = '}'; body[257] = 0;
    conn(0); st0 = started;
    CHECK(post_job(0, body, NULL, 5) == 413 && has("Connection: close") && started == st0, "H6 257-byte body -> 413");
    conn(0); memset(big, ' ', 1000); big[0] = '{'; big[999] = '}'; big[1000] = 0;
    CHECK(post_job(0, big, NULL, 5) == 413, "H6 W-6 body_too_large (1000) -> 413");
    conn(0); send_str(0, "POST /api/job HTTP/1.1\r\nContent-Length: 4294967297\r\n\r\n{");
    CHECK(req(0, "", 5) == 413, "H6 Content-Length 2^32+1 -> 413, not wrapped to 1 (got %d)", R.code);
    for (i = 0; i < sizeof bad400 / sizeof bad400[0]; i++) {
        conn(0); snprintf(h, sizeof h, "POST /api/job HTTP/1.1\r\n%s\r\n{}", bad400[i]);
        CHECK(req(0, h, 5) == 400 && has("Connection: close"), "H6 %.30s -> 400 (got %d)", bad400[i], R.code);
    }
    CHECK(started == 1, "H6 nothing else started");
}

static void h7_deadline(void)
{
    const char *sl = "GET /api/s HTTP/1.1\r\nHost: b\r\nX-Slow: abcdefghijklmnop";
    uint32_t t0; int i;
    fresh(); conn(0); t0 = g_ms;
    for (i = 0; i < 20 && !P[0].closes; i++) { send_bytes(0, sl + i, 1); run(1000); }
    CHECK(P[0].closes == 1 && next_resp(0, &R) == 0 && R.code == 408 && has("Connection: close"), "H7 slowloris -> 408 and close");
    CHECK(P[0].t_close - t0 >= 10000 && P[0].t_close - t0 <= 10003, "H7 closed 10 s after the first byte (%u ms)", (unsigned)(P[0].t_close - t0));
    conn(1); t0 = g_ms;
    send_str(1, "POST /api/job HTTP/1.1\r\nContent-Length: 50\r\n\r\n{\"kind\":\"pi");
    run(10500);
    CHECK(P[1].closes == 1 && next_resp(1, &R) == 0 && R.code == 408 && started == 0, "H7 body never completed -> 408, nothing started");
    conn(2); run(30000);
    CHECK(P[2].out_len == 0 && P[2].closes == 0 && P[2].aborts == 0, "H7 a silent connection is left to the TCP engine's idle timer");
}

static void h8_ping(void)
{
    char h[256]; size_t i, bl = strlen(ping_body);
    int v;
    fresh();
    for (v = 0; v < 3; v++) {
        conn(0); memset(&lp, 0, sizeof lp);
        snprintf(h, sizeof h, "POST /api/job HTTP/1.1\r\nCookie: sid=4242\r\nContent-Length: %u\r\n\r\n", (unsigned)bl);
        send_str(0, h);
        if (v == 0) send_str(0, ping_body);                                   /* same segment */
        else if (v == 1) { run(3); send_str(0, ping_body); }                  /* separate */
        else for (i = 0; i < bl; i++) { send_bytes(0, ping_body + i, 1); run(1); }   /* byte by byte */
        CHECK(req(0, "", 5) == 200, "H8 variant %d -> 200 (got %d)", v, R.code);
        CHECK(!strcmp(R.body, "{\"ok\":true,\"job\":{\"id\":5,\"state\":\"running\"}}"), "H8 variant %d body: %s", v, R.body);
        CHECK(lp.target == 0xC0A80120u && lp.count == 5 && lp.size == 100 && lp.ivl == 200 && lp.timeout == 900 && lp.init == 4242,
              "H8 variant %d fields", v);
    }
    conn(0);
    CHECK(post_job(0, "{ \"kind\" : \"ping\" ,\n \"target\"\t:\t\"10.0.0.2\" }", NULL, 5) == 200
          && lp.target == 0x0A000002u && lp.count == 10 && lp.size == 56 && lp.ivl == 1000 && lp.timeout == 1000 && lp.init == 0,
          "H8 whitespace and defaults (10 / 56 / 1000 / 1000)");
    CHECK(started == 4 && violations == 0, "H8 four jobs started");
}

static void h9_iperf(void)
{
    fresh(); conn(0);
    CHECK(post_job(0, "{\"kind\":\"iperf3\",\"peer\":\"10.1.2.3\",\"port\":5202,\"proto\":\"udp\",\"reverse\":true,"
                      "\"duration_s\":30,\"len\":1200,\"bitrate\":10000000000}", "Cookie: sid=9\r\n", 5) == 200, "H9 UDP job -> 200");
    CHECK(li.peer == 0x0A010203u && li.port == 5202 && li.prm.udp == 1 && li.prm.reverse == 1 && li.prm.time_s == 30
          && li.prm.len == 1200 && li.prm.bandwidth_bps == 10000000000ull && li.init == 9, "H9 UDP fields incl. 64-bit bitrate");
    CHECK(post_job(0, "{\"kind\":\"iperf3\",\"peer\":\"10.1.2.3\"}", NULL, 5) == 200 && li.prm.udp == 0 && li.prm.reverse == 0
          && li.prm.len == 131072 && li.prm.time_s == 10 && li.port == 5201 && li.prm.bandwidth_bps == 0, "H9 TCP defaults");
    CHECK(post_job(0, "{\"kind\":\"iperf3\",\"peer\":\"10.1.2.3\",\"proto\":\"udp\",\"reverse\":false}", NULL, 5) == 200
          && li.prm.udp == 1 && li.prm.len == 1400 && li.prm.reverse == 0, "H9 UDP default length 1400");
    CHECK(post_job(0, "{\"kind\":\"iperf3\",\"peer\":\"10.1.2.3\",\"proto\":\"tcp\"}", NULL, 5) == 200 && li.prm.udp == 0, "H9 explicit tcp");
}

static void h10_invalid(void)
{
    static const char *bodies[] = {
        "{}", "not json", "{\"kind\":\"pong\",\"target\":\"10.0.0.1\"}", "{\"kind\":\"ping\"}",
        "{\"kind\":\"ping\",\"target\":\"10..0.1\"}", "{\"kind\":\"ping\",\"target\":\"1.2.3\"}",
        "{\"kind\":\"ping\",\"target\":\"256.1.1.1\"}", "{\"kind\":\"ping\",\"target\":\"1.2.3.4x\"}",
        "{\"kind\":\"ping\",\"target\":\"1.2.3.4.5\"}", "{\"kind\":\"ping\",\"target\":\"0001.2.3.4\"}",
        "{\"kind\":\"ping\",\"target\":\"\"}", "{\"kind\":\"ping\",\"target\":10}",
        "{\"kind\":\"ping\",\"target\":\"10.0.0.1\",\"count\":65546}",
        "{\"kind\":\"ping\",\"target\":\"10.0.0.1\",\"size\":65592}",
        "{\"kind\":\"ping\",\"target\":\"10.0.0.1\",\"count\":-1}",
        "{\"kind\":\"ping\",\"target\":\"10.0.0.1\",\"count\":\"5\"}",
        "{\"kind\":\"ping\",\"target\":\"10.0.0.1\",\"count\":1.5}",
        "{\"kind\":\"ping\",\"target\":\"10.0.0.1\",\"count\":1e3}",
        "{\"kind\":\"ping\",\"target\":\"10.0.0.1\",\"timeout_ms\":99999999999}",
        "{\"kind\":\"ping\",\"target\":\"10.0.0.1\",\"count\":2000}",
        "{\"kind\":\"iperf3\",\"peer\":\"10.0.0.1\",\"proto\":\"sctp\"}",
        "{\"kind\":\"iperf3\",\"peer\":\"10.0.0.1\",\"reverse\":\"yes\"}",
        "{\"kind\":\"iperf3\",\"peer\":\"10.0.0.1\",\"port\":0}",
        "{\"kind\":\"iperf3\",\"peer\":\"10.0.0.1\",\"port\":70000}",
        "{\"kind\":\"iperf3\",\"peer\":\"10.0.0.1\",\"bitrate\":99999999999999999999}",
        "{\"kind\":\"iperf3\"}",
    };
    unsigned i;
    fresh(); conn(0);
    for (i = 0; i < sizeof bodies / sizeof bodies[0]; i++) {
        int st0 = started;
        CHECK(post_job(0, bodies[i], NULL, 5) == 400 && started == st0 && !strcmp(R.body, "{\"error\":\"invalid job parameters\"}"),
              "H10 %s -> 400, nothing started (got %d)", bodies[i], R.code);
    }
    CHECK(P[0].closes == 0, "H10 a refused job keeps the connection");
    s_busy = 1;
    CHECK(post_job(0, ping_body, NULL, 5) == 409 && !strcmp(R.body, "{\"busy\":true,\"job\":{\"id\":5,\"state\":\"running\"}}") && started == 0,
          "H10 busy -> 409 with the running job: %s", R.body);
    s_busy = 0; s_ping_ret = -1;
    CHECK(post_job(0, ping_body, NULL, 5) == 409 && !strcmp(R.body, "{\"busy\":true}"), "H10 start refused as busy -> 409");
}

static void h11_no_replay(void)
{
    int calls;
    fresh(); conn(0);
    CHECK(post_job(0, "{\"kind\":\"ping\",\"target\":\"10.0.0.7\"}", NULL, 5) == 200 && started == 1, "H11 first job started");
    calls = ping_calls;
    CHECK(req(0, "POST /api/job HTTP/1.1\r\nContent-Length: 0\r\n\r\n", 5) == 400 && started == 1 && ping_calls == calls,
          "H11 empty body (Content-Length: 0) -> 400, the previous body is not replayed");
    CHECK(req(0, "POST /api/job HTTP/1.1\r\n\r\n", 5) == 400 && started == 1, "H11 no Content-Length -> 400");
    s_pad = 1000;
    CHECK(req(0, "GET /api/s HTTP/1.1\r\n\r\n", 10) == 200 && tele_ok(&R, 1000), "H11 a long response over the body area");
    CHECK(req(0, "POST /api/job HTTP/1.1\r\nContent-Length: 0\r\n\r\n", 5) == 400 && started == 1, "H11 still 400 afterwards");
}

static void h12_keys_cookies(void)
{
    fresh(); conn(0);
    CHECK(post_job(0, "{\"note\":\"kind\",\"kind\":\"ping\",\"target\":\"10.0.0.2\"}", NULL, 5) == 200 && lp.target == 0x0A000002u,
          "H12 a value equal to a key name does not hide the key");
    CHECK(post_job(0, "{\"x\":\"proto\",\"proto\":\"udp\",\"kind\":\"iperf3\",\"peer\":\"10.0.0.9\"}", NULL, 5) == 200
          && li.prm.udp == 1 && li.prm.len == 1400, "H12 \"proto\" as a value first, then the real key");
    conn(0); CHECK(post_job(0, ping_body, "Cookie: a=1; xsid=9; sid=77\r\n", 5) == 200 && lp.init == 77, "H12 cookie sid, not xsid (got %u)", (unsigned)lp.init);
    conn(0); CHECK(post_job(0, ping_body, "Cookie: xsid=9\r\n", 5) == 200 && lp.init == 0, "H12 only xsid -> no session");
    conn(0); CHECK(post_job(0, ping_body, "Cookie: sid=99999999999\r\n", 5) == 200 && lp.init == 0, "H12 sid beyond 32 bits ignored, not wrapped");
    conn(0); strcpy(big, "User-Agent: "); memset(big + 12, 'u', 300); strcpy(big + 312, "\r\nCookie:sid=31337\r\n");
    CHECK(post_job(0, ping_body, big, 5) == 200 && lp.init == 31337, "H12 cookie after a long header line, no space after the colon");
}

static void h13_root(void)
{
    const char *c; unsigned long sid; size_t i; int ok;
    fresh(); conn(0);
    CHECK(req(0, "GET / HTTP/1.1\r\nHost: b\r\n\r\n", 5) == 200 && has("Content-Type: text/html; charset=utf-8") && !has("Content-Encoding"),
          "H13 no web image -> fallback page");
    CHECK(strstr(R.body, "sampleAgeMs") && strstr(R.body, "jobId") && strstr(R.body, "jobState") && R.blen <= BODY_AREA,
          "H13 fallback carries the browser_sessions.py contract and fits (%u B)", (unsigned)R.blen);
    c = strstr(R.head, "Set-Cookie: sid=");
    CHECK(c && strstr(c, "; Path=/; SameSite=Strict\r\n"), "H13 Set-Cookie sid");
    sid = c ? strtoul(c + 16, NULL, 10) : 0;
    CHECK(sid != 0 && post_job(0, ping_body, NULL, 5) == 200 && lp.init == sid, "H13 the new session id is the job initiator on this connection");
    conn(1); CHECK(req(1, "GET / HTTP/1.1\r\nCookie: sid=555\r\n\r\n", 5) == 200 && !has("Set-Cookie"), "H13 known session: no Set-Cookie");
    install_web(5000); conn(2); P[2].tx_room = 300;
    CHECK(req(2, "GET /index.html HTTP/1.1\r\nCookie: sid=1\r\n\r\n", 40) == 200 && has("Content-Encoding: gzip") && has("Cache-Control: max-age=60")
          && !has("no-store") && R.blen == 5000, "H13 installed image streamed with its length (%u B)", (unsigned)R.blen);
    for (ok = 1, i = 0; i < R.blen; i++) if ((uint8_t)R.body[i] != web_byte(i)) { ok = 0; break; }
    CHECK(ok, "H13 streamed bytes equal PART_WEB+12.. (first difference at %u)", (unsigned)i);
    CHECK(req(2, "GET /api/s HTTP/1.1\r\n\r\n", 5) == 200 && done(2), "H13 keep-alive after the stream");
    install_web(40 * 1024 - 11); conn(3);
    CHECK(req(3, "GET / HTTP/1.1\r\n\r\n", 5) == 200 && !has("Content-Encoding"), "H13 image length over the partition -> fallback");
    CHECK(flash_oob == 0 && violations == 0, "H13 Flash reads stay inside PART_WEB");
}

static void h14_meta(void)
{
    fresh(); conn(0); P[0].tx_room = 100;
    CHECK(req(0, "GET /api/meta HTTP/1.1\r\n\r\n", 60) == 200 && R.blen == telemetry_meta_len
          && !memcmp(R.body, telemetry_meta_json, telemetry_meta_len) && has("Content-Type: application/json"),
          "H14 /api/meta streamed exactly through 100-byte windows (%u of %u B)", (unsigned)R.blen, telemetry_meta_len);
    CHECK(req(0, "GET /api/s HTTP/1.1\r\n\r\n", 5) == 200 && violations == 0, "H14 keep-alive after the stream");
}

static void h15_shared(void)
{
    int s, ok; uint32_t t0; unsigned long n0;
    fresh(); s_pad = 1000;
    conn(0); conn(1); P[0].tx_room = P[1].tx_room = 200;
    send_str(0, "GET /api/s HTTP/1.1\r\n\r\n"); send_str(1, "GET /api/s HTTP/1.1\r\n\r\n");
    run(40);
    CHECK(next_resp(0, &R) == 0 && R.code == 200 && tele_ok(&R, 1000), "H15 slot 0 complete and uncorrupted");
    n0 = strtoul(R.body + 5, NULL, 10);
    CHECK(next_resp(1, &R) == 0 && R.code == 200 && tele_ok(&R, 1000) && strtoul(R.body + 5, NULL, 10) != n0, "H15 slot 1 its own render");
    fresh(); s_pad = 1000;
    for (s = 0; s < 6; s++) { conn(s); P[s].tx_room = 128; send_str(s, "GET /api/s HTTP/1.1\r\n\r\n"); }
    run(200);
    for (ok = 1, s = 0; s < 6; s++) ok &= next_resp(s, &R) == 0 && R.code == 200 && tele_ok(&R, 1000);
    CHECK(ok && violations == 0, "H15 six slots at once, all answered correctly");

    fresh(); conn(0); conn(1); P[0].tx_room = 0; t0 = g_ms;
    send_str(0, "GET /api/s HTTP/1.1\r\n\r\n"); run(2);
    send_str(1, "GET /api/s HTTP/1.1\r\n\r\n");
    for (s = 0; s < 8000 && next_resp(1, &R) != 0; s++) run(1);
    CHECK(R.code == 200 && P[0].aborts == 1, "H15 a peer that stopped reading is aborted; the next slot is answered");
    CHECK(P[0].t_close - t0 >= 5000 && P[0].t_close - t0 <= 5005, "H15 abort after 5 s without progress (%u ms)", (unsigned)(P[0].t_close - t0));

    fresh(); conn(0); conn(1);
    {
        char body[101], h[128];
        memset(body, ' ', 100); memcpy(body, "{\"kind\":\"ping\",\"target\":\"10.0.0.3\"", 34); body[99] = '}'; body[100] = 0;
        snprintf(h, sizeof h, "POST /api/job HTTP/1.1\r\nContent-Length: 100\r\n\r\n%.20s", body);
        send_str(0, h); run(5);
        CHECK(req(1, "GET /api/s HTTP/1.1\r\n\r\n", 5) == 200, "H15 a trickled POST body does not hold the shared buffer");
        CHECK(req(0, body + 20, 5) == 200 && lp.target == 0x0A000003u, "H15 the POST completes afterwards");
    }
    fresh(); conn(0); conn(1); P[0].tx_room = 0;
    send_str(0, "GET /api/s HTTP/1.1\r\n\r\n"); run(2);
    P[0].state = TCP_ST_CLOSED; P[0].flags = TCP_F_RST;
    CHECK(req(1, "GET /api/s HTTP/1.1\r\n\r\n", 5) == 200, "H15 RST from a slot holding the buffer frees it");
}

static void h16_connection(void)
{
    fresh();
    conn(0); CHECK(req(0, "GET /api/s HTTP/1.0\r\n\r\n", 5) == 200 && has("Connection: close"), "H16 HTTP/1.0 -> close");
    CHECK(P[0].closes == 1, "H16 closed after the HTTP/1.0 response");
    conn(0); CHECK(req(0, "GET /api/s HTTP/1.1\r\nConnection: Close\r\n\r\n", 5) == 200 && P[0].closes == 1, "H16 Connection: Close");
    conn(0); CHECK(req(0, "GET /api/s HTTP/1.1\r\nContent-Length: 5\r\n\r\nhello", 5) == 200 && P[0].closes == 1,
                   "H16 GET with a body -> answered, then closed (the body is not parsed as a request)");
    conn(0); send_str(0, "GET /api/s HT"); run(3);
    conn(0); CHECK(req(0, "GET /api/id HTTP/1.1\r\n\r\n", 5) == 200 && done(0) && strstr(R.body, "\"mac\""), "H16 new connection mid-request starts clean");
    conn(0); P[0].state = TCP_ST_CLOSE_WAIT; run(2);
    CHECK(P[0].closes == 1 && P[0].out_len == 0, "H16 half-close without a request -> close");
    conn(0); send_str(0, "GET /api/s HTTP/1.1\r\n\r\n"); P[0].state = TCP_ST_CLOSE_WAIT; run(5);
    CHECK(next_resp(0, &R) == 0 && R.code == 200 && P[0].closes == 1, "H16 half-close after a request -> answered, then closed");
}

static void h17_overflow(void)
{
    fresh(); conn(0); s_pad = 1300;
    CHECK(req(0, "GET /api/s HTTP/1.1\r\n\r\n", 5) == 500 && !strcmp(R.body, "{\"error\":\"response too large\"}") && !has("Connection: close"),
          "H17 render overflow -> 500, keep-alive");
    /* {"n":k,"pad":"..."} is 16 + pad bytes for a 1-digit k; the writer keeps one byte for its
     * terminator, so the largest body is BODY_AREA - 1 */
    s_pad = BODY_AREA - 17;
    CHECK(req(0, "GET /api/s HTTP/1.1\r\n\r\n", 5) == 200 && tele_ok(&R, s_pad) && R.blen == BODY_AREA - 1, "H17 the largest body that fits (%u B)", (unsigned)R.blen);
    s_pad = BODY_AREA - 16;
    CHECK(req(0, "GET /api/s HTTP/1.1\r\n\r\n", 5) == 500, "H17 one byte more -> 500");
    CHECK(P[0].closes == 0 && violations == 0, "H17 connection still usable");
}

static void h18_header_fits(void)
{
    const char *c;
    fresh(); tm.c[0].last_raw = 0xFFFFFFF0u; conn(5);
    CHECK(req(5, "GET / HTTP/1.1\r\n\r\n", 5) == 200, "H18 fallback page with Set-Cookie");
    c = strstr(R.head, "sid=");
    CHECK(c && strspn(c + 4, "0123456789") == 10, "H18 a 10-digit session id");
    CHECK(strlen(R.head) < BODY_OFF_DOC, "H18 header %u B < BODY_OFF %d", (unsigned)strlen(R.head), BODY_OFF_DOC);
    CHECK(has("Connection: keep-alive\r\n\r\n") && done(5), "H18 header complete, body framed exactly");
}

int main(void)
{
    http_init(&cfg, &cal, &ntp);
    h1_jsonw(); h2_basic(); h3_routes(); h4_request_line(); h5_head(); h6_content_length();
    h7_deadline(); h8_ping(); h9_iperf(); h10_invalid(); h11_no_replay(); h12_keys_cookies();
    h13_root(); h14_meta(); h15_shared(); h16_connection(); h17_overflow(); h18_header_fits();
    CHECK(violations == 0, "no RX/TX ring rule was broken (%d)", violations);
    printf("test_http: %d checks, %d failures -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
