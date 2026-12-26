/* MRV308_Rebuild - HTTP server. STATUS: written offline 2026-12-03, not compiled.
 *
 * Six slots (tcp_engine slots 0..5); a seventh client is answered by the FPGA's stateless
 * 503 responder without involving this code (WEB-04). Each slot is an independent session.
 * One request per connection at a time, processed in order (no pipelining). Responses with
 * a JSON body are rendered into ONE shared buffer (8 KiB SRAM part) with an exact
 * Content-Length, then fed to the slot's TX ring as space allows; the UI page streams
 * from external Flash, /api/meta from MCU Flash. Limits: request line <= 63 chars (414),
 * head <= 4096 bytes and <= 40 lines (431; longer header lines are truncated to their first
 * 63 chars), POST body <= 256 bytes (413), idle/half-open timeouts enforced by tcp_engine.
 * Host unit tests: fw/test/test_http.c (H1-H18) drive http_poll() through a model of the
 * TCP slot rings. */
#include "http.h"
#include "fpga_link.h"
#include "spiflash.h"
#include "telemetry.h"
#include "jobs.h"
#include "journal.h"
#include "hal.h"
#include <string.h>

#define HTTP_SLOTS 6
#define RESP_MAX   1400
#define BODY_OFF   224                 /* body rendered here, header placed in front; the longest
                                          header (fallback page + Set-Cookie) is ~180 bytes */
#define BODY_MAX   256
#define HEAD_MAX   4096                /* request head bytes (request line + headers) */
#define REQ_TIMEOUT_MS 10000u          /* whole request (head + body) must arrive within this;
                                          a trickling client (slowloris) is never "idle" for the
                                          TCP engine's idle timer, so the server bounds it here */
#define SEND_STALL_MS 5000u            /* a peer that takes no response byte for this long (zero
                                          window) is aborted: it would otherwise hold the shared
                                          buffer, and every other slot's JSON, for as long as the
                                          TCP engine keeps the connection */

enum { H_IDLE = 0, H_REQ, H_BODY, H_WAIT_BUF, H_SEND_BUF, H_SEND_WEB };
enum { M_NONE = 0, M_GET, M_POST, M_OTHER };

typedef struct {
    uint8_t  st, method, close_after, line_n, first_line, nlines, web_const, has_clen;
    uint16_t bad, head_n;
    uint16_t clen, body_n;
    uint16_t code;                     /* status of the response being sent */
    uint32_t sid;
    uint32_t t_req;                    /* hal_ms() of the first byte of the current request */
    uint32_t t_prog;                   /* hal_ms() of the last response byte the peer took */
    uint32_t web_off, web_end;
    char     line[64];
    char     path[48];
} hslot_t;

static hslot_t hs[HTTP_SLOTS];
static char    resp[RESP_MAX];
static int8_t  owner = -1;             /* slot holding resp[] */
static uint16_t resp_len, resp_off;
static uint32_t ok_responses;          /* 2xx responses handed to TCP completely (boot step 10) */
uint32_t http_ok_count(void) { return ok_responses; }
static const config_t *g_cfg; static const cal_t *g_cal; static const sntp_t *g_ntp;

/* Fallback page when no web assets are installed (PART_WEB). It already satisfies the
 * browser_sessions.py contract: body data-sample-age-ms / data-job-id / data-job-state. */
static const char fallback_html[] =
"<!doctype html><meta charset=utf-8><title>MRV308_Rebuild</title>"
"<style>body{font:14px monospace;margin:1em}pre{white-space:pre-wrap}</style>"
"<h3>MRV308_Rebuild</h3><p>Web UI assets are not installed; raw telemetry follows.</p><pre id=o></pre>"
"<script>let rx=0,lt=-1;const b=document.body;"
"async function p(){try{const r=await fetch('/api/s',{cache:'no-store'});const j=await r.json();"
"if(j.t!==lt){lt=j.t;rx=Date.now();}b.dataset.jobId=j.job.id;b.dataset.jobState=j.job.state;"
"document.getElementById('o').textContent=JSON.stringify(j,null,1);}catch(e){}}"
"setInterval(()=>{b.dataset.sampleAgeMs=rx?Date.now()-rx:1e9;},200);setInterval(p,1000);p();</script>";

void http_init(const config_t *cfg, const cal_t *cal, const sntp_t *ntp)
{
    memset(hs, 0, sizeof hs); owner = -1;
    g_cfg = cfg; g_cal = cal; g_ntp = ntp;
}

/* ------------------------------------------------------------------ helpers */
static int starts_ci(const char *s, const char *p)
{
    for (; *p; s++, p++) {
        char a = *s, b = *p;
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return 0;
    }
    return 1;
}
static int is_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* Decimal digits at *s, at least one, value <= max; advances *s. -1 = no digits or above max.
 * Numbers never wrap: "4294967297" is not 1 (Content-Length, job fields, query values). */
static int dec(const char **s, uint64_t max, uint64_t *out)
{
    const char *p = *s; uint64_t v = 0;
    if (*p < '0' || *p > '9') return -1;
    for (; *p >= '0' && *p <= '9'; p++) {
        uint64_t d = (uint64_t)(*p - '0');
        if (v > (max - d) / 10u) return -1;
        v = v * 10u + d;
    }
    *s = p; *out = v;
    return 0;
}

static const char *json_find(const char *js, const char *key)       /* value after "key": */
{
    size_t kl = strlen(key); const char *p = js;
    while ((p = strchr(p, '"')) != NULL) {
        if (!strncmp(p + 1, key, kl) && p[kl + 1] == '"') {
            const char *v = p + kl + 2;
            while (is_ws(*v)) v++;
            if (*v == ':') {                  /* a key, not a string value that equals the key name */
                v++; while (is_ws(*v)) v++;
                return v;
            }
        }
        p++;
    }
    return NULL;
}
/* Job fields: absent -> default; present but not a plain integer within max (negative, quoted,
 * fraction, exponent, too large) -> *bad, so the request gets 400 instead of a value the
 * client did not ask for (a 16-bit field must not turn 65546 into 10). */
static uint64_t jnum(const char *js, const char *k, uint64_t dflt, uint64_t max, int *bad)
{
    const char *v = json_find(js, k); uint64_t x;
    if (!v) return dflt;
    if (dec(&v, max, &x) || (*v != ',' && *v != '}' && !is_ws(*v))) { *bad = 1; return dflt; }
    return x;
}
static int jbool(const char *js, const char *k, int *bad)
{
    const char *v = json_find(js, k);
    if (!v) return 0;
    if (!strncmp(v, "true", 4)) return 1;
    if (strncmp(v, "false", 5)) *bad = 1;
    return 0;
}
static int jstr_is(const char *js, const char *k, const char *val)
{ const char *v = json_find(js, k); size_t n = strlen(val); return v && *v == '"' && !strncmp(v + 1, val, n) && v[n + 1] == '"'; }
static uint32_t jip(const char *js, const char *k)            /* "a.b.c.d" exactly; 0 = absent or invalid */
{
    const char *v = json_find(js, k); uint32_t ip = 0; int i;
    if (!v || *v++ != '"') return 0;
    for (i = 0; i < 4; i++) {
        const char *d = v; uint64_t o;
        if (dec(&v, 255, &o) || v - d > 3) return 0;          /* empty, > 255 or "0001" */
        ip = (ip << 8) | (uint32_t)o;
        if (*v++ != (i < 3 ? '.' : '"')) return 0;
    }
    return ip;
}
static uint32_t query_u32(const char *path, const char *k, uint32_t dflt)    /* missing or invalid -> dflt */
{
    const char *q = strchr(path, '?'); size_t kl = strlen(k);
    while (q) {
        q++;
        if (!strncmp(q, k, kl) && q[kl] == '=') {
            const char *v = q + kl + 1; uint64_t x;
            return (dec(&v, 0xFFFFFFFFu, &x) || (*v && *v != '&')) ? dflt : (uint32_t)x;
        }
        q = strchr(q, '&');
    }
    return dflt;
}

static void reset_slot(hslot_t *h)
{
    if (owner >= 0 && &hs[owner] == h) owner = -1;
    memset(h, 0, sizeof *h);
    h->st = H_REQ; h->first_line = 1;
}

/* ------------------------------------------------------------------ response assembly */
static void finish_resp(int slot, int code, const char *ctype, size_t body_len, const char *extra)
{
    jw_t w; hslot_t *h = &hs[slot];
    const char *reason = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 404 ? "Not Found" :
                         code == 405 ? "Method Not Allowed" : code == 408 ? "Request Timeout" : code == 409 ? "Conflict" : code == 413 ? "Payload Too Large" :
                         code == 414 ? "URI Too Long" : code == 431 ? "Request Header Fields Too Large" : "Internal Server Error";
    /* header rendered in place into resp[0 .. BODY_OFF) (it is shorter than BODY_OFF, so the
     * body waiting at resp[BODY_OFF] is untouched), then the body is moved down behind it */
    jw_init(&w, resp, BODY_OFF);
    jw_raw(&w, "HTTP/1.1 "); jw_u64(&w, (uint64_t)code); jw_ch(&w, ' '); jw_raw(&w, reason);
    jw_raw(&w, "\r\nContent-Type: "); jw_raw(&w, ctype);
    jw_raw(&w, "\r\nCache-Control: no-store\r\nContent-Length: "); jw_u64(&w, body_len);
    if (extra) jw_raw(&w, extra);
    jw_raw(&w, h->close_after ? "\r\nConnection: close\r\n\r\n" : "\r\nConnection: keep-alive\r\n\r\n");
    if (w.bad) { h->close_after = 1; }
    memmove(resp + w.n, resp + BODY_OFF, body_len);
    resp_len = (uint16_t)(w.n + body_len); resp_off = 0;
    h->code = (uint16_t)code;
    h->st = H_SEND_BUF; h->t_prog = hal_ms();
}

static void json_error(int slot, int code, const char *msg)
{
    jw_t w;
    jw_init(&w, resp + BODY_OFF, RESP_MAX - BODY_OFF);
    jw_obj(&w); jw_key(&w, "error"); jw_str(&w, msg); jw_end(&w);
    if (code == 408 || code == 413 || code == 414 || code == 431 || code == 400) hs[slot].close_after = 1;
    finish_resp(slot, code, "application/json", w.n, NULL);
}

/* Header into resp[], body streamed afterwards by H_SEND_WEB from external Flash
 * (web assets) or from MCU Flash (/api/meta), so neither needs SRAM. */
static void stream_resp(int slot, const char *head, uint32_t off, uint32_t len, uint8_t from_const, const char *extra)
{
    hslot_t *h = &hs[slot]; jw_t x;
    jw_init(&x, resp, RESP_MAX);
    jw_raw(&x, "HTTP/1.1 200 OK\r\n"); jw_raw(&x, head); jw_raw(&x, "\r\nContent-Length: "); jw_u64(&x, len);
    if (extra) jw_raw(&x, extra);
    jw_raw(&x, h->close_after ? "\r\nConnection: close\r\n\r\n" : "\r\nConnection: keep-alive\r\n\r\n");
    resp_len = (uint16_t)x.n; resp_off = 0;
    h->web_off = off; h->web_end = off + len; h->web_const = from_const;
    h->code = 200;
    h->st = H_SEND_BUF; h->t_prog = hal_ms();
}

/* exact path match, optionally followed by a query string */
static int path_is(const char *p, const char *r) { size_t n = strlen(r); return !strncmp(p, r, n) && (p[n] == 0 || p[n] == '?'); }

static void route(int slot)
{
    hslot_t *h = &hs[slot];
    jw_t w; int code = 200;
    const char *p = h->path;
    jw_init(&w, resp + BODY_OFF, RESP_MAX - BODY_OFF);

    if (h->method == M_GET && (path_is(p, "/") || path_is(p, "/index.html"))) {
        uint32_t hdr[3]; static char extra[64];
        jw_t e;
        spiflash_read(PART_WEB, hdr, sizeof hdr);
        jw_init(&e, extra, sizeof extra);
        if (!h->sid) {                                   /* session identity for the journal (not auth) */
            h->sid = hal_ms() ^ (uint32_t)slot ^ tm.c[0].last_raw;
            jw_raw(&e, "\r\nSet-Cookie: sid="); jw_u64(&e, h->sid); jw_raw(&e, "; Path=/; SameSite=Strict");
        }
        if (hdr[0] == WEB_MAGIC && hdr[1] > 0 && hdr[1] <= WEB_MAX)
            /* the gzip body streams from PART_WEB; CRC (hdr[2]) is checked at install time */
            stream_resp(slot, "Content-Type: text/html; charset=utf-8\r\nContent-Encoding: gzip\r\nCache-Control: max-age=60",
                        PART_WEB + 12, hdr[1], 0, extra);
        else {
            memcpy(resp + BODY_OFF, fallback_html, sizeof fallback_html - 1);
            finish_resp(slot, 200, "text/html; charset=utf-8", sizeof fallback_html - 1, extra);
        }
        return;
    }
    if (h->method == M_GET && path_is(p, "/api/meta")) {
        stream_resp(slot, "Content-Type: application/json\r\nCache-Control: no-store", 0, telemetry_meta_len, 1, NULL);
        return;
    }
    if (h->method == M_GET && path_is(p, "/api/s"))        { telemetry_render(&w, g_cal, g_ntp, g_cfg); }
    else if (h->method == M_GET && path_is(p, "/api/id"))  { telemetry_render_id(&w, g_cfg, g_cal); }
    else if (h->method == M_GET && path_is(p, "/api/ctr")) { telemetry_render_counters(&w); }
    else if (h->method == M_GET && path_is(p, "/api/ctr2")) { telemetry_render_proto(&w); }
    else if (h->method == M_GET && path_is(p, "/api/job")) { jobs_render_current(&w); }
    else if (h->method == M_GET && path_is(p, "/api/journal/info")) { jobs_render_journal_info(&w); }
    else if (h->method == M_GET && path_is(p, "/api/journal/rec")) {
        if (jobs_render_journal_rec(&w, query_u32(p, "seq", 0))) { json_error(slot, 404, "no such job summary"); return; }
    }
    else if (h->method == M_GET && path_is(p, "/api/journal/ivl")) {
        if (jobs_render_journal_ivl(&w, query_u32(p, "seq", 0), query_u32(p, "from", 0))) { json_error(slot, 404, "no such job summary"); return; }
    }
    else if (h->method == M_GET && path_is(p, "/api/journal")) {
        uint32_t before = query_u32(p, "before", 0), n = query_u32(p, "n", 6), next;
        if (n > 6) n = 6;                               /* rows also stop early when the buffer is nearly full */
        jw_obj(&w); jw_key(&w, "items");
        next = jobs_render_journal(&w, before, n);
        jw_key(&w, "next"); jw_u64(&w, next); jw_end(&w);
    }
    else if (h->method == M_POST && !strcmp(p, "/api/job/stop")) { jobs_stop(); jw_raw(&w, "{\"ok\":true}"); }
    else if (h->method == M_POST && !strcmp(p, "/api/job")) {
        /* body is in resp[BODY_OFF + 600 ...], copied there by the H_BODY state. Without a
         * body that area holds stale bytes (an earlier POST, part of an earlier response):
         * they must never be parsed, or an empty POST would replay the previous job. */
        const char *b = h->clen ? resp + BODY_OFF + 600 : "";
        int r = -3, bad = 0;
        if (jobs_busy()) {
            code = 409; jw_obj(&w); jw_key(&w, "busy"); jw_raw(&w, "true"); jw_key(&w, "job"); jobs_render_current(&w); jw_end(&w);
        } else {
            if (jstr_is(b, "kind", "ping")) {
                uint32_t ip = jip(b, "target");
                uint16_t count = (uint16_t)jnum(b, "count", 10, 0xFFFFu, &bad), size = (uint16_t)jnum(b, "size", 56, 0xFFFFu, &bad);
                uint16_t ivl = (uint16_t)jnum(b, "interval_ms", 1000, 0xFFFFu, &bad);
                uint32_t tmo = (uint32_t)jnum(b, "timeout_ms", 1000, 0xFFFFFFFFu, &bad);
                if (ip && !bad) r = jobs_start_ping(ip, count, size, ivl, tmo, h->sid);  /* ranges: jobs.c */
            } else if (jstr_is(b, "kind", "iperf3")) {
                iperf3_params_t prm; uint32_t ip = jip(b, "peer"); uint16_t port;
                memset(&prm, 0, sizeof prm);
                prm.udp = (uint8_t)jstr_is(b, "proto", "udp");
                if (!prm.udp && json_find(b, "proto") && !jstr_is(b, "proto", "tcp")) bad = 1;
                prm.reverse = (uint8_t)jbool(b, "reverse", &bad);
                prm.time_s = (uint32_t)jnum(b, "duration_s", 10, 0xFFFFFFFFu, &bad);
                prm.len = (uint32_t)jnum(b, "len", prm.udp ? 1400 : 131072, 0xFFFFFFFFu, &bad);
                prm.bandwidth_bps = jnum(b, "bitrate", 0, 0xFFFFFFFFFFFFFFFFull, &bad);
                port = (uint16_t)jnum(b, "port", 5201, 0xFFFFu, &bad);
                if (ip && port && !bad) r = jobs_start_iperf_client(ip, port, &prm, h->sid);
            }
            if (r == 0) { jw_obj(&w); jw_key(&w, "ok"); jw_raw(&w, "true"); jw_key(&w, "job"); jobs_render_current(&w); jw_end(&w); }
            else if (r == -1) { code = 409; jw_raw(&w, "{\"busy\":true}"); }
            else { code = 400; jw_raw(&w, "{\"error\":\"invalid job parameters\"}"); }
        }
    }
    else if (h->method != M_GET && h->method != M_POST) { json_error(slot, 405, "method"); return; }
    else { json_error(slot, 404, "not found"); return; }

    if (w.bad) { json_error(slot, 500, "response too large"); return; }
    finish_resp(slot, code, "application/json", w.n, NULL);
}

/* ------------------------------------------------------------------ request parsing */
static void request_line(hslot_t *h)
{
    char *sp1, *sp2;
    sp1 = strchr(h->line, ' ');
    if (!sp1) { h->bad = 400; return; }
    *sp1 = 0;
    h->method = !strcmp(h->line, "GET") ? M_GET : !strcmp(h->line, "POST") ? M_POST : M_OTHER;
    sp2 = strchr(sp1 + 1, ' ');
    if (!sp2) { h->bad = 400; return; }
    *sp2 = 0;
    if ((size_t)(sp2 - sp1 - 1) >= sizeof h->path) { h->bad = 414; return; }
    strcpy(h->path, sp1 + 1);
    if (!strncmp(sp2 + 1, "HTTP/1.0", 8)) h->close_after = 1;
}

static void header_line(hslot_t *h)
{
    if (starts_ci(h->line, "content-length:")) {
        /* digits only: "-1", "5x", "5, 5" or a second Content-Length is 400, never guessed
         * (a wrong length desynchronises the connection: body bytes read as a request) */
        const char *v = h->line + 15; uint64_t n;
        while (*v == ' ' || *v == '\t') v++;
        if (*v < '0' || *v > '9' || h->has_clen) { h->bad = 400; return; }
        if (dec(&v, 0xFFFFFFFFu, &n) || n > BODY_MAX) { h->bad = 413; return; }
        while (*v == ' ' || *v == '\t') v++;
        if (*v) { h->bad = 400; return; }
        h->clen = (uint16_t)n; h->has_clen = 1;
    } else if (starts_ci(h->line, "transfer-encoding:")) {
        h->bad = 400;                          /* chunked bodies are not supported */
    } else if (starts_ci(h->line, "connection:")) {
        const char *v = h->line + 11; while (*v == ' ') v++;
        if (starts_ci(v, "close")) h->close_after = 1;
    } else if (starts_ci(h->line, "cookie:")) {
        const char *s = h->line + 7; uint64_t id;
        while ((s = strstr(s, "sid=")) != NULL) {               /* the cookie named sid, not "xsid" */
            if (s[-1] == ' ' || s[-1] == ';' || s[-1] == ':') {
                const char *v = s + 4;
                if (!dec(&v, 0xFFFFFFFFu, &id)) h->sid = (uint32_t)id;
                break;
            }
            s += 4;
        }
    }
}

/* returns 1 when the request head is complete */
static int feed(hslot_t *h, char c)
{
    if (h->head_n < 0xFFFFu) h->head_n++;
    if (h->head_n > HEAD_MAX && !h->bad) h->bad = 431;  /* total head size bound */
    if (c == '\r') return 0;
    if (c != '\n') {
        /* Browsers send header lines far longer than 63 characters (User-Agent, Accept,
         * sec-ch-ua). Only the prefix of a header line is needed (Content-Length,
         * Connection, Cookie), so a long header line is truncated, not refused. A long
         * request line cannot carry a path that fits h->path: 414. */
        if ((size_t)h->line_n + 1u >= sizeof h->line) { if (h->first_line && !h->bad) h->bad = 414; return 0; }
        h->line[h->line_n++] = c; h->line[h->line_n] = 0;
        return 0;
    }
    if (h->line_n == 0) return h->first_line ? 0 : 1;   /* blank line ends the head */
    if (++h->nlines > 40 && !h->bad) h->bad = 431;      /* bounded header count (WEB-06) */
    /* the first error wins: a truncated over-long request line has no second space, and
     * parsing it would turn the 414 into a 400 */
    if (h->first_line) { if (!h->bad) request_line(h); h->first_line = 0; }
    else if (!h->bad) header_line(h);
    h->line_n = 0; h->line[0] = 0;
    return 0;
}

/* ------------------------------------------------------------------ main poll */
void http_poll(const slot_status_t st[NSLOTS])
{
    static uint8_t tmp[64];
    int s;
    for (s = 0; s < HTTP_SLOTS; s++) {
        hslot_t *h = &hs[s];
        const slot_status_t *t = &st[s];
        uint16_t avail = t->rx_avail;

        if (t->flags & TCP_F_CONN) reset_slot(h);               /* new connection */
        if (t->state != TCP_ST_EST && t->state != TCP_ST_CLOSE_WAIT) {
            if (h->st != H_IDLE) { if (owner == s) owner = -1; h->st = H_IDLE; }
            if (t->flags) (void)netif_cmd((unsigned)s, TCP_CMD_ACKEV);   /* frees a CLOSED slot */
            continue;
        }
        if (t->flags) (void)netif_cmd((unsigned)s, TCP_CMD_ACKEV);

        switch (h->st) {
        case H_REQ:
            while (avail && h->st == H_REQ) {
                uint16_t k = avail > sizeof tmp ? sizeof tmp : avail, i;
                if (!h->head_n) h->t_req = hal_ms();            /* first byte of this request */
                netif_rx((unsigned)s, tmp, k); avail = (uint16_t)(avail - k);
                for (i = 0; i < k; i++) {
                    if (feed(h, (char)tmp[i])) {
                        h->st = (h->method == M_POST && h->clen && !h->bad) ? H_BODY : H_WAIT_BUF;
                        if (h->clen && h->method != M_POST) h->close_after = 1;  /* its unread body
                                                       would be parsed as the next request */
                        /* Bytes after the head in this chunk can only be a POST body (no
                         * pipelining). The line buffer is free now: stash them there (<= 63)
                         * until the shared buffer is ours. */
                        h->line_n = 0; h->body_n = 0;
                        for (i++; i < k && h->st == H_BODY && h->line_n < sizeof h->line; i++)
                            h->line[h->line_n++] = (char)tmp[i];
                        break;
                    }
                }
            }
            if (t->state == TCP_ST_CLOSE_WAIT && h->st == H_REQ) { (void)netif_cmd((unsigned)s, TCP_CMD_CLOSE); h->st = H_IDLE; }
            break;
        case H_BODY:
            /* The shared buffer is taken only when the whole body can be copied at once. The
             * body (<= 256 B) fits the 512 B RX ring behind the consumed head, so it waits
             * there: a client trickling its body never holds the buffer every other slot's
             * response needs (the 10 s request deadline below still bounds the wait). */
            if ((uint32_t)h->line_n + avail < h->clen || (owner >= 0 && owner != s)) break;
            owner = (int8_t)s;
            h->body_n = (uint16_t)(h->line_n < h->clen ? h->line_n : h->clen);   /* stashed bytes first */
            memcpy(resp + BODY_OFF + 600, h->line, h->body_n);
            h->line_n = 0;
            while (h->body_n < h->clen) {
                uint16_t k = (uint16_t)(h->clen - h->body_n); if (k > sizeof tmp) k = sizeof tmp;
                netif_rx((unsigned)s, tmp, k);
                memcpy(resp + BODY_OFF + 600 + h->body_n, tmp, k); h->body_n = (uint16_t)(h->body_n + k);
            }
            resp[BODY_OFF + 600 + h->body_n] = 0; h->st = H_WAIT_BUF;
            break;
        default: break;
        }

        /* request deadline (W-6 slowloris): answer 408 and close */
        if ((h->st == H_REQ || h->st == H_BODY) && h->head_n && hal_ms() - h->t_req > REQ_TIMEOUT_MS) {
            if (owner == s) owner = -1;
            h->bad = 408; h->close_after = 1; h->st = H_WAIT_BUF;
        }

        if (h->st == H_WAIT_BUF && (owner < 0 || owner == s)) {
            owner = (int8_t)s;
            if (h->bad) json_error(s, h->bad, "bad request");
            else route(s);
        }
        if (h->st == H_SEND_BUF && owner == s) {
            uint16_t room = t->tx_free, k = (uint16_t)(resp_len - resp_off);
            if (k > room) k = room;
            if (k) { netif_tx((unsigned)s, (const uint8_t *)resp + resp_off, k); netif_commit((unsigned)s); resp_off = (uint16_t)(resp_off + k); h->t_prog = hal_ms(); }
            else if (hal_ms() - h->t_prog > SEND_STALL_MS) {
                owner = -1; (void)netif_cmd((unsigned)s, TCP_CMD_ABORT); h->st = H_IDLE;   /* see SEND_STALL_MS */
                continue;
            }
            if (resp_off >= resp_len) {
                owner = -1;
                if (!h->web_end && h->code >= 200 && h->code < 300) ok_responses++;
                if (h->web_end) h->st = H_SEND_WEB;
                else if (h->close_after) { (void)netif_cmd((unsigned)s, TCP_CMD_CLOSE); h->st = H_IDLE; }
                else { uint32_t sid = h->sid; reset_slot(h); h->sid = sid; }
            }
        } else if (h->st == H_SEND_WEB) {
            uint16_t room = t->tx_free;
            if (room) h->t_prog = hal_ms();
            else if (hal_ms() - h->t_prog > SEND_STALL_MS) { (void)netif_cmd((unsigned)s, TCP_CMD_ABORT); h->st = H_IDLE; continue; }
            while (room && h->web_off < h->web_end) {
                uint16_t k = (uint16_t)(h->web_end - h->web_off); if (k > room) k = room; if (k > sizeof tmp) k = sizeof tmp;
                if (h->web_const) netif_tx((unsigned)s, (const uint8_t *)telemetry_meta_json + h->web_off, k);
                else { spiflash_read(h->web_off, tmp, k); netif_tx((unsigned)s, tmp, k); }
                h->web_off += k; room = (uint16_t)(room - k);
            }
            netif_commit((unsigned)s);
            if (h->web_off >= h->web_end) {
                ok_responses++;                          /* streamed responses are 200 */
                if (h->close_after) { (void)netif_cmd((unsigned)s, TCP_CMD_CLOSE); h->st = H_IDLE; }
                else { uint32_t sid = h->sid; reset_slot(h); h->sid = sid; }
            }
        }
    }
}
