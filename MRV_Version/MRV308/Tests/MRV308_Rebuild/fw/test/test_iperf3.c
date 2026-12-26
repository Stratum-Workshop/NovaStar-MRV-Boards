/* MRV308_Rebuild - host unit tests for fw/iperf3_ctrl.c (TEST-02/03/04/07).
 * STATUS: written offline 2026-12-04, not compiled, not run. Plain C99, no framework:
 *   gcc -std=c99 -Wall -Wextra -O1 -I.. test_iperf3.c ../iperf3_ctrl.c -o test_iperf3 && ./test_iperf3
 * (fw/test/run_tests.ps1 does this with gcc, clang or MSVC). Exit code 0 = all pass.
 *
 * The hooks are a recording model of fw/jobs.c: every control, data and UDP byte the
 * module sends is kept and checked byte for byte, and the fast path returns fixed
 * counters. The wire format is the reading of esnet/iperf marked VERIFY in
 * iperf3_ctrl.h; these tests pin the module to that reading. Only the lab run
 * (docs/05, TEST-02..04 against a stock iperf3) shows the reading is right.
 *
 *  I1  server, TCP: cookie -> PARAM_EXCHANGE, parameters -> CREATE_STREAMS, data cookie
 *      -> TEST_START + TEST_RUNNING with the fast path armed as TCP sink on 5201,
 *      TEST_END -> fast path read once -> EXCHANGE_RESULTS, client results parsed,
 *      server results exactly as expected, DISPLAY_RESULTS, IPERF_DONE -> DONE, one close
 *  I2  the same exchange delivered one byte per call gives the same bytes on the wire
 *  I3  server, TCP -R: TCP source, sender_has_retransmits 1, retransmits reported
 *  I4  server, UDP and UDP -R: connect datagram "9876" -> reply "6789" to the sender's
 *      ports, a TCP data connection and datagrams from another host or of another
 *      length ignored, UDP sink results (jitter s, errors = lost, packets = rx + lost)
 *  I5  parameters outside the profile -> SERVER_ERROR + i_errno + errno (9 bytes), job
 *      FAILED UNSUPPORTED, never started: -P 2, --bidir, -n, -k, -O, auth, -t 0 / 601 /
 *      none, UDP -l 15 / 1473 / none, SCTP, "tcp":false. Edges accepted: -t 600,
 *      -l 16 / 1472, no protocol key (TCP, as stock), -R, -M, whitespace
 *  I6  numbers that wrap: -P 2^32+1, -t 2^64+1, -O 2^64, UDP -l 2^32+16, -M 70000 refused
 *  I7  framing: parameter length 0 and 769 -> SERVER_ERROR PROTOCOL; exactly 768 taken;
 *      client results longer than 768 -> SERVER_ERROR, fast path already stopped
 *  I8  UDP connect variants: big-endian client, legacy 123456789 both byte orders get
 *      987654321 back in the same order; a stray 4-byte datagram gets no reply and the
 *      real one that follows is still taken; a refused reply send -> PROTOCOL
 *  I9  data cookie: bytes before the data connection and a connection from another host
 *      ignored; one wrong byte -> SERVER_ERROR COOKIE, fast path never armed
 *  I10 busy: another job running -> ACCESS_DENIED (one 0xFF byte), REFUSED_BUSY, nothing
 *      else; a second client during a running test leaves that test untouched
 *  I11 server ends: CLIENT_TERMINATE, wrong byte while waiting for streams, wait-state
 *      timeout at 10 s (not before), running timeout at -t + 10 s, peer close, cancel ->
 *      SERVER_TERMINATE, fast path refusal, control TX refusal
 *  I12 client, TCP and UDP: connect, cookie of 36 base32 chars + NUL, parameter JSON,
 *      data cookie on the data connection, UDP "9876" from the local port, reply checked,
 *      test ended by the client at -t, results exchanged, IPERF_DONE -> DONE
 *  I13 client message order: DISPLAY_RESULTS before results, TEST_RUNNING before
 *      TEST_START, a second PARAM_EXCHANGE -> PROTOCOL; the server ending the test first
 *      stops the fast path before our results are built; ACCESS_DENIED, SERVER_ERROR
 *      after its 8 code bytes, SERVER_TERMINATE, unknown byte, timeouts
 *  I14 client start: -t 0 / 601, UDP -l bounds, busy, connect refused; cancel before the
 *      connection sends nothing, cancel while running sends CLIENT_TERMINATE
 *  I15 a new job starts clean: no fail reason or peer results left from the last one */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "iperf3_ctrl.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define PIP   0xC0A80164u                       /* 192.168.1.100, the peer */
#define OTHER 0xC0A80165u                       /* 192.168.1.101 */

/* --------------------------------------------------------------------- recording hooks */
static struct {
    uint8_t  ctrl[4096]; size_t nctrl; int budget;          /* budget < 0: unlimited sends */
    int      closes;
    int      connects, connect_fail; uint32_t conn_ip; uint16_t conn_port;
    int      dconnects; uint32_t dconn_ip; uint16_t dconn_port;
    uint8_t  data[128]; size_t ndata;
    int      nudp, udp_fail; uint32_t u_ip[4]; uint16_t u_pp[4], u_lp[4]; uint8_t u_b[4][8]; size_t u_n[4];
    int      arms, arm_fail; iperf3_fp_mode_t mode; iperf3_params_t aprm; uint32_t a_ip; uint16_t a_pp, a_lp;
    int      stops, reads; iperf3_fp_result_t fr;
    uint32_t now, rnd; uint8_t busy;
    int      ev[32]; int nev;
} H;
static iperf3_ctx_t C;
static size_t rd;                               /* read cursor in H.ctrl */
static int BW;                                  /* 1: deliver one byte per call */

static int k_ctrl_send(void *u, const uint8_t *p, size_t n)
{
    (void)u;
    if (H.budget == 0 || H.nctrl + n > sizeof H.ctrl) return -1;
    if (H.budget > 0) H.budget--;
    memcpy(&H.ctrl[H.nctrl], p, n); H.nctrl += n;
    return 0;
}
static void k_ctrl_close(void *u) { (void)u; H.closes++; }
static int k_ctrl_connect(void *u, uint32_t ip, uint16_t port)
{ (void)u; H.connects++; H.conn_ip = ip; H.conn_port = port; return H.connect_fail ? -1 : 0; }
static int k_data_connect(void *u, uint32_t ip, uint16_t port)
{ (void)u; H.dconnects++; H.dconn_ip = ip; H.dconn_port = port; return 0; }
static int k_data_send(void *u, const uint8_t *p, size_t n)
{
    (void)u;
    if (H.ndata + n > sizeof H.data) return -1;
    memcpy(&H.data[H.ndata], p, n); H.ndata += n;
    return 0;
}
static int k_udp_send(void *u, uint32_t ip, uint16_t pp, uint16_t lp, const uint8_t *p, size_t n)
{
    (void)u;
    if (H.udp_fail) return -1;
    if (H.nudp < 4 && n <= 8) {
        int i = H.nudp;
        H.u_ip[i] = ip; H.u_pp[i] = pp; H.u_lp[i] = lp; memcpy(H.u_b[i], p, n); H.u_n[i] = n;
    }
    H.nudp++;
    return 0;
}
static int k_fast_arm(void *u, iperf3_fp_mode_t m, const iperf3_params_t *p, uint32_t ip, uint16_t pp, uint16_t lp)
{
    (void)u;
    H.arms++; H.mode = m; H.aprm = *p; H.a_ip = ip; H.a_pp = pp; H.a_lp = lp;
    return H.arm_fail ? -1 : 0;
}
static void k_fast_stop(void *u) { (void)u; H.stops++; }
static void k_fast_read(void *u, iperf3_fp_result_t *r) { (void)u; H.reads++; *r = H.fr; }
static uint32_t k_now(void *u) { (void)u; return H.now; }
static uint32_t k_rand(void *u) { (void)u; H.rnd = H.rnd * 1664525u + 1013904223u; return H.rnd >> 8; }
static uint8_t k_busy(void *u) { (void)u; return H.busy; }
static void k_event(void *u, iperf3_event_t e) { (void)u; if (H.nev < 32) H.ev[H.nev++] = (int)e; }

static void fresh(void)
{
    iperf3_hooks_t h;
    memset(&H, 0, sizeof H);
    H.budget = -1; H.now = 100000u; H.rnd = 12345u; H.busy = 37;
    rd = 0;
    memset(&h, 0, sizeof h);
    h.ctrl_send = k_ctrl_send; h.ctrl_close = k_ctrl_close; h.ctrl_connect = k_ctrl_connect;
    h.data_connect = k_data_connect; h.data_send = k_data_send; h.udp_send = k_udp_send;
    h.fast_arm = k_fast_arm; h.fast_stop = k_fast_stop; h.fast_read = k_fast_read;
    h.now_ms = k_now; h.random32 = k_rand; h.cpu_busy_pct = k_busy; h.event = k_event;
    iperf3_init(&C, &h);
}

static int last_ev(void) { return H.nev ? H.ev[H.nev - 1] : 0; }

/* --------------------------------------------------------------------- wire helpers */
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static int nb(void) { return rd < H.nctrl ? H.ctrl[rd++] : -1; }         /* next control byte sent */
static int peek(void) { return rd < H.nctrl ? H.ctrl[rd] : -1; }
static int drained(void) { return rd == H.nctrl; }

static int next_json(char *out, size_t cap)    /* BE32 length + JSON, as sent */
{
    uint32_t n;
    out[0] = 0;
    if (H.nctrl - rd < 4) return -1;
    n = be32(&H.ctrl[rd]);
    if ((size_t)n + 1 > cap || H.nctrl - rd - 4 < n) return -1;
    memcpy(out, &H.ctrl[rd + 4], n); out[n] = 0;
    rd += 4 + n;
    return (int)n;
}

static int server_error_sent(void)             /* SERVER_ERROR, i_errno (any), errno 0 */
{
    int i, ok = (nb() == 0xFE);
    for (i = 0; i < 4; i++) if (nb() < 0) ok = 0;
    for (i = 0; i < 4; i++) if (nb() != 0) ok = 0;
    return ok;
}

static void feed(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    size_t i;
    if (BW) for (i = 0; i < n; i++) iperf3_on_ctrl_bytes(&C, &b[i], 1);
    else iperf3_on_ctrl_bytes(&C, b, n);
}
static void feed1(int v) { uint8_t b = (uint8_t)v; iperf3_on_ctrl_bytes(&C, &b, 1); }
static void feed_json(const char *js, int tail)   /* length + JSON [+ one state byte], one call */
{
    static uint8_t b[2048];
    size_t n = strlen(js), t = 4 + n;
    put32(b, (uint32_t)n); memcpy(&b[4], js, n);
    if (tail >= 0) b[t++] = (uint8_t)tail;
    feed(b, t);
}
static void dfeed(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    size_t i;
    if (BW) for (i = 0; i < n; i++) iperf3_on_data_bytes(&C, &b[i], 1);
    else iperf3_on_data_bytes(&C, b, n);
}

/* --------------------------------------------------------------------- a JSON validator */
static const char *jv_ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++; return p; }
static const char *jv_str(const char *p)
{
    if (*p != '"') return NULL;
    for (p++; *p && *p != '"'; p++) {
        if ((unsigned char)*p < 0x20) return NULL;
        if (*p == '\\' && !*++p) return NULL;
    }
    return *p == '"' ? p + 1 : NULL;
}
static const char *jv_num(const char *p)
{
    const char *s;
    if (*p == '-') p++;
    if (*p == '0') p++;
    else if (*p >= '1' && *p <= '9') while (*p >= '0' && *p <= '9') p++;
    else return NULL;
    if (*p == '.') { s = ++p; while (*p >= '0' && *p <= '9') p++; if (p == s) return NULL; }
    if (*p == 'e' || *p == 'E') {
        p++; if (*p == '+' || *p == '-') p++;
        s = p; while (*p >= '0' && *p <= '9') p++; if (p == s) return NULL;
    }
    return p;
}
static const char *jv_val(const char *p, int d)
{
    if (d > 8) return NULL;
    p = jv_ws(p);
    if (*p == '{') {
        p = jv_ws(p + 1);
        if (*p == '}') return p + 1;
        for (;;) {
            if (!(p = jv_str(p))) return NULL;
            p = jv_ws(p);
            if (*p != ':') return NULL;
            if (!(p = jv_val(p + 1, d + 1))) return NULL;
            p = jv_ws(p);
            if (*p == ',') { p = jv_ws(p + 1); continue; }
            return *p == '}' ? p + 1 : NULL;
        }
    }
    if (*p == '[') {
        p = jv_ws(p + 1);
        if (*p == ']') return p + 1;
        for (;;) {
            if (!(p = jv_val(p, d + 1))) return NULL;
            p = jv_ws(p);
            if (*p == ',') { p++; continue; }
            return *p == ']' ? p + 1 : NULL;
        }
    }
    if (*p == '"') return jv_str(p);
    if (strncmp(p, "true", 4) == 0 || strncmp(p, "null", 4) == 0) return p + 4;
    if (strncmp(p, "false", 5) == 0) return p + 5;
    return jv_num(p);
}
static int json_ok(const char *s) { const char *e = jv_val(s, 0); return e && *jv_ws(e) == 0; }

/* --------------------------------------------------------------------- fixtures */
static const uint8_t CK[IPERF3_COOKIE_SIZE] = "abcdefghijklmnopqrstuvwxyz234567abcd";   /* 36 + NUL */

/* parameter JSON in the key order a stock 3.16 client sends (VERIFY) */
#define TCPJ(omit, tm, num, bc, par, extra) \
    "{\"tcp\":true,\"omit\":" omit ",\"time\":" tm ",\"num\":" num ",\"blockcount\":" bc \
    ",\"parallel\":" par ",\"len\":131072,\"pacing_timer\":1000" extra ",\"client_version\":\"3.16\"}"
#define UDPJ(tm, len, extra) \
    "{\"udp\":true,\"omit\":0,\"time\":" tm ",\"num\":0,\"blockcount\":0,\"parallel\":1,\"len\":" len \
    ",\"bandwidth\":1048576,\"pacing_timer\":1000" extra ",\"client_version\":\"3.16\"}"
#define P_TCP TCPJ("0", "10", "0", "0", "1", "")
#define P_UDP UDPJ("5", "1448", "")

static const char CLI_RES[] =
    "{\"cpu_util_total\":1.5,\"cpu_util_user\":0.5,\"cpu_util_system\":1.0,\"sender_has_retransmits\":1,"
    "\"congestion_used\":\"cubic\",\"streams\":[{\"id\":1,\"bytes\":1176000000,\"retransmits\":3,\"jitter\":0,"
    "\"errors\":0,\"omitted_errors\":0,\"packets\":0,\"omitted_packets\":0,\"start_time\":0,\"end_time\":10.000123}]}";
static const char SRV_RES[] =
    "{\"cpu_util_total\":2.0,\"cpu_util_user\":1.0,\"cpu_util_system\":1.0,\"sender_has_retransmits\":0,"
    "\"streams\":[{\"id\":1,\"bytes\":1249000000,\"retransmits\":-1,\"jitter\":0,\"errors\":0,"
    "\"omitted_errors\":0,\"packets\":0,\"omitted_packets\":0,\"start_time\":0,\"end_time\":10.000200}]}";

static void fr_tcp(void)
{
    memset(&H.fr, 0, sizeof H.fr);
    H.fr.payload_bytes = 1250000000ull; H.fr.retransmits = 7;
    H.fr.start_us = 1000000u; H.fr.end_us = 11000500u;        /* 10.000500 s */
}
static void fr_udp(int sender)
{
    memset(&H.fr, 0, sizeof H.fr);
    H.fr.payload_bytes = 1448000u; H.fr.packets = 1000;
    if (!sender) { H.fr.lost = 5; H.fr.out_of_order = 2; H.fr.jitter_us_q16 = 80904192u; }  /* 1234.5 us */
    H.fr.start_us = 1000000u; H.fr.end_us = 6000000u;          /* 5.000000 s */
}

/* the results JSON iperf3_ctrl.c must send, cpu 37 % from k_busy */
static void expect_res(char *out, int shr, unsigned long long bytes, long retx, const char *jit,
                       unsigned long long err, unsigned long long pk, const char *end)
{
    sprintf(out, "{\"cpu_util_total\":37,\"cpu_util_user\":37,\"cpu_util_system\":0,\"sender_has_retransmits\":%d,"
                 "\"streams\":[{\"id\":1,\"bytes\":%llu,\"retransmits\":%ld,\"jitter\":%s,\"errors\":%llu,"
                 "\"omitted_errors\":0,\"packets\":%llu,\"omitted_packets\":0,\"start_time\":0,\"end_time\":%s}]}",
            shr, bytes, retx, jit, err, pk, end);
}

/* server: accept, cookie, PARAM_EXCHANGE, parameters; returns the next byte sent (not consumed) */
static int srv_open(const char *js)
{
    iperf3_on_ctrl_accept(&C, PIP, 0);
    feed(CK, sizeof CK);
    CHECK(nb() == IPERF3_PARAM_EXCHANGE, "PARAM_EXCHANGE after the cookie");
    feed_json(js, -1);
    return peek();
}

static void srv_tcp_running(void)
{
    iperf3_on_data_accept(&C, PIP);
    CHECK(C.st == S_SRV_DATA_COOKIE, "data connection taken, st %d", (int)C.st);
    dfeed(CK, sizeof CK);
    CHECK(nb() == IPERF3_TEST_START, "TEST_START");
    CHECK(nb() == IPERF3_TEST_RUNNING, "TEST_RUNNING");
    CHECK(C.st == S_RUNNING, "running, st %d", (int)C.st);
}

/* --------------------------------------------------------------------- server, TCP */
static void run_srv_tcp(int rev)
{
    char js[1024], want[1024];
    fr_tcp();
    CHECK(srv_open(rev ? TCPJ("0", "10", "0", "0", "1", ",\"reverse\":true") : P_TCP) == IPERF3_CREATE_STREAMS,
          "rev %d: parameters accepted", rev);
    nb();
    CHECK(H.nev == 1 && H.ev[0] == IPERF3_EV_JOB_START, "JOB_START once the parameters are valid");
    CHECK(C.prm.time_s == 10 && C.prm.len == 131072 && C.prm.reverse == rev && !C.prm.udp
          && strcmp(C.prm.client_version, "3.16") == 0, "parameters read");
    CHECK(H.arms == 0, "fast path not armed before the data connection");
    srv_tcp_running();
    CHECK(H.arms == 1 && H.mode == (rev ? IPERF3_FP_TCP_SOURCE : IPERF3_FP_TCP_SINK) && H.a_ip == PIP
          && H.a_pp == 0 && H.a_lp == IPERF3_DEFAULT_PORT && H.aprm.time_s == 10, "fast path armed, mode %d", (int)H.mode);
    CHECK(H.nev == 2 && H.ev[1] == IPERF3_EV_JOB_RUNNING, "JOB_RUNNING");
    H.now += 15000u; iperf3_poll(&C);
    CHECK(C.st == S_RUNNING && H.stops == 0 && drained(), "the server never ends the test itself");
    feed1(IPERF3_TEST_END);
    CHECK(H.stops == 1 && H.reads == 1, "TEST_END stops and reads the fast path once");
    CHECK(nb() == IPERF3_EXCHANGE_RESULTS, "EXCHANGE_RESULTS");
    feed_json(CLI_RES, -1);
    expect_res(want, rev, 1250000000ull, rev ? 7 : -1, "0.000000000", 0, 0, "10.000500");
    CHECK(next_json(js, sizeof js) > 0 && strcmp(js, want) == 0, "server results\n  got  %s\n  want %s", js, want);
    CHECK(json_ok(js), "server results are valid JSON");
    CHECK(nb() == IPERF3_DISPLAY_RESULTS, "DISPLAY_RESULTS");
    CHECK(C.peer_bytes == 1176000000ull && C.peer_retransmits == 3, "client results parsed");
    CHECK(C.st == S_SRV_WAIT_DONE && H.closes == 0, "waiting for IPERF_DONE");
    feed1(IPERF3_IPERF_DONE);
    CHECK(C.st == S_IDLE && H.nev == 3 && H.ev[2] == IPERF3_EV_JOB_DONE && C.fail_reason == IPERF3_FAIL_NONE
          && H.closes == 1 && H.stops == 1 && drained(), "DONE, one close, fast path read once");
}

static void i1_i2_i3_server_tcp(void)
{
    static uint8_t save[4096];
    size_t ns;
    fresh(); BW = 0; run_srv_tcp(0);
    memcpy(save, H.ctrl, H.nctrl); ns = H.nctrl;
    fresh(); BW = 1; run_srv_tcp(0);
    CHECK(H.nctrl == ns && memcmp(save, H.ctrl, ns) == 0, "I2: byte-per-call delivery sends the same bytes");
    BW = 0;
    fresh(); run_srv_tcp(1);                                   /* I3 */
}

/* --------------------------------------------------------------------- server, UDP */
static void run_srv_udp(int rev)
{
    char js[1024], want[1024];
    fr_udp(rev);
    CHECK(srv_open(rev ? UDPJ("5", "1448", ",\"reverse\":true") : P_UDP) == IPERF3_CREATE_STREAMS, "UDP accepted");
    nb();
    CHECK(C.prm.udp && C.prm.len == 1448 && C.prm.bandwidth_bps == 1048576u && C.prm.time_s == 5, "UDP parameters");
    iperf3_on_data_accept(&C, PIP);
    CHECK(C.st == S_SRV_WAIT_STREAM, "UDP test: a TCP data connection is not taken");
    iperf3_on_udp(&C, OTHER, 40000, 5201, (const uint8_t *)"9876", 4);
    iperf3_on_udp(&C, PIP, 40000, 5201, (const uint8_t *)"9876", 3);
    CHECK(H.nudp == 0 && C.st == S_SRV_WAIT_STREAM, "other host / other length ignored");
    iperf3_on_udp(&C, PIP, 40000, 5201, (const uint8_t *)"9876", 4);
    CHECK(H.nudp == 1 && H.u_ip[0] == PIP && H.u_pp[0] == 40000 && H.u_lp[0] == 5201 && H.u_n[0] == 4
          && memcmp(H.u_b[0], "6789", 4) == 0, "connect reply \"6789\" to the sender");
    CHECK(H.arms == 1 && H.mode == (rev ? IPERF3_FP_UDP_SOURCE : IPERF3_FP_UDP_SINK) && H.a_ip == PIP
          && H.a_pp == 40000 && H.a_lp == 5201 && H.aprm.len == 1448 && H.aprm.bandwidth_bps == 1048576u,
          "UDP fast path armed on the client's data port, mode %d", (int)H.mode);
    CHECK(nb() == IPERF3_TEST_START && nb() == IPERF3_TEST_RUNNING && C.st == S_RUNNING, "UDP running");
    feed1(IPERF3_TEST_END);
    CHECK(nb() == IPERF3_EXCHANGE_RESULTS, "EXCHANGE_RESULTS");
    feed_json(CLI_RES, -1);
    if (rev) expect_res(want, 0, 1448000ull, -1, "0.000000000", 0, 1000, "5.000000");
    else     expect_res(want, 0, 1448000ull, -1, "0.001234500", 5, 1005, "5.000000");
    CHECK(next_json(js, sizeof js) > 0 && strcmp(js, want) == 0, "UDP results\n  got  %s\n  want %s", js, want);
    CHECK(nb() == IPERF3_DISPLAY_RESULTS, "DISPLAY_RESULTS");
    feed1(IPERF3_IPERF_DONE);
    CHECK(C.st == S_IDLE && last_ev() == IPERF3_EV_JOB_DONE && drained(), "UDP DONE");
}

static void i4_server_udp(void)
{
    fresh(); run_srv_udp(0);
    fresh(); run_srv_udp(1);
}

/* --------------------------------------------------------------------- parameters */
static void refused(const char *js, const char *why)
{
    fresh();
    CHECK(srv_open(js) == 0xFE, "%s: refused", why);
    CHECK(server_error_sent() && drained(), "%s: SERVER_ERROR + i_errno + errno, nothing else", why);
    CHECK(C.st == S_IDLE && H.nev == 1 && H.ev[0] == IPERF3_EV_JOB_FAILED && C.fail_reason == IPERF3_FAIL_UNSUPPORTED
          && H.arms == 0 && H.closes == 1, "%s: FAILED UNSUPPORTED without JOB_START", why);
}
static void accepted(const char *js, const char *why)
{
    fresh();
    CHECK(srv_open(js) == IPERF3_CREATE_STREAMS, "%s: accepted", why);
    CHECK(C.st == S_SRV_WAIT_STREAM && H.nev == 1 && H.ev[0] == IPERF3_EV_JOB_START, "%s: started", why);
}

static void i5_profile(void)
{
    refused(TCPJ("0", "10", "0", "0", "2", ""), "-P 2");
    refused(TCPJ("0", "10", "0", "0", "1", ",\"bidirectional\":true"), "--bidir");
    refused(TCPJ("0", "10", "100", "0", "1", ""), "-n");
    refused(TCPJ("0", "10", "0", "5", "1", ""), "-k");
    refused(TCPJ("2", "10", "0", "0", "1", ""), "-O 2");
    refused(TCPJ("0", "10", "0", "0", "1", ",\"authtoken\":\"QUJD\""), "auth");
    refused(TCPJ("0", "0", "0", "0", "1", ""), "-t 0");
    refused(TCPJ("0", "601", "0", "0", "1", ""), "-t 601");
    refused("{\"tcp\":true,\"parallel\":1,\"len\":131072}", "no time");
    refused(UDPJ("5", "15", ""), "UDP -l 15");
    refused(UDPJ("5", "1473", ""), "UDP -l 1473");
    refused("{\"udp\":true,\"time\":5,\"parallel\":1,\"bandwidth\":1048576}", "UDP without len");
    refused("{\"sctp\":true,\"omit\":0,\"time\":10,\"parallel\":1,\"len\":65536}", "SCTP");   /* was taken as TCP */
    refused("{\"tcp\":false,\"time\":10}", "tcp false");

    accepted(TCPJ("0", "600", "0", "0", "1", ""), "-t 600");
    accepted(UDPJ("5", "16", ""), "UDP -l 16");
    accepted(UDPJ("5", "1472", ""), "UDP -l 1472");
    accepted("{\"time\":10,\"parallel\":1,\"len\":131072}", "no protocol key -> TCP");
    accepted("{ \"tcp\" : true , \"time\" :\t10 }", "whitespace");
    accepted(TCPJ("0", "10", "0", "0", "1", ",\"MSS\":1400"), "-M 1400");
    CHECK(C.prm.mss == 1400, "MSS read");
    accepted(TCPJ("0", "10", "0", "0", "1", ",\"reverse\":true"), "-R");
    CHECK(C.prm.reverse == 1, "reverse read");
}

static void i6_wrapping_numbers(void)
{
    refused(TCPJ("0", "10", "0", "0", "4294967297", ""), "-P 2^32+1 (read as 1 before)");
    refused(TCPJ("0", "18446744073709551617", "0", "0", "1", ""), "-t 2^64+1 (read as 1 before)");
    refused(TCPJ("18446744073709551616", "10", "0", "0", "1", ""), "-O 2^64 (read as 0 before)");
    refused(UDPJ("5", "4294967312", ""), "UDP -l 2^32+16 (read as 16 before)");
    refused(TCPJ("0", "10", "0", "0", "1", ",\"MSS\":70000"), "-M 70000");
    refused(TCPJ("0", "10", "0", "0", "-2147483649", ""), "-P below INT32_MIN");
}

static void i7_framing(void)
{
    static char big[800];
    uint8_t l[4];
    size_t n;
    fresh();
    iperf3_on_ctrl_accept(&C, PIP, 0); feed(CK, sizeof CK); nb();
    put32(l, 0); feed(l, 4);
    CHECK(server_error_sent() && drained() && C.fail_reason == IPERF3_FAIL_PROTOCOL && C.st == S_IDLE, "length 0");

    fresh();
    iperf3_on_ctrl_accept(&C, PIP, 0); feed(CK, sizeof CK); nb();
    put32(l, IPERF3_JSON_MAX + 1); feed(l, 4);
    CHECK(server_error_sent() && C.fail_reason == IPERF3_FAIL_PROTOCOL, "length 769 refused, not truncated");

    strcpy(big, "{\"tcp\":true,\"time\":10");
    n = strlen(big);
    memset(&big[n], ' ', IPERF3_JSON_MAX - 1 - n);
    big[IPERF3_JSON_MAX - 1] = '}'; big[IPERF3_JSON_MAX] = 0;
    accepted(big, "exactly 768 bytes");

    fresh(); fr_tcp();
    srv_open(P_TCP); nb(); srv_tcp_running();
    feed1(IPERF3_TEST_END); nb();
    put32(l, IPERF3_JSON_MAX + 1); feed(l, 4);
    CHECK(server_error_sent() && C.fail_reason == IPERF3_FAIL_PROTOCOL && H.stops == 1 && H.reads == 1,
          "client results over 768 bytes refused; fast path stopped once");
}

static void udp_variant(const uint8_t m[4], const uint8_t r[4], const char *why)
{
    fresh(); fr_udp(0);
    srv_open(P_UDP); nb();
    iperf3_on_udp(&C, PIP, 40000, 5201, m, 4);
    CHECK(H.nudp == 1 && memcmp(H.u_b[0], r, 4) == 0 && C.st == S_RUNNING, "%s: reply %02X %02X %02X %02X",
          why, H.u_b[0][0], H.u_b[0][1], H.u_b[0][2], H.u_b[0][3]);
}

static void i8_udp_connect(void)
{
    static const uint8_t be_m[4] = { '6', '7', '8', '9' }, be_r[4] = { '9', '8', '7', '6' };
    static const uint8_t lle_m[4] = { 0x15, 0xCD, 0x5B, 0x07 }, lle_r[4] = { 0xB1, 0x68, 0xDE, 0x3A };
    static const uint8_t lbe_m[4] = { 0x07, 0x5B, 0xCD, 0x15 }, lbe_r[4] = { 0x3A, 0xDE, 0x68, 0xB1 };
    udp_variant(be_m, be_r, "big-endian client");
    udp_variant(lle_m, lle_r, "legacy little-endian");          /* got 07 5B CD 15 before */
    udp_variant(lbe_m, lbe_r, "legacy big-endian");

    fresh(); fr_udp(0);
    srv_open(P_UDP); nb();
    iperf3_on_udp(&C, PIP, 40000, 5201, (const uint8_t *)"abcd", 4);
    CHECK(H.nudp == 0 && H.arms == 0 && C.st == S_SRV_WAIT_STREAM, "stray datagram: no reply, still waiting");
    iperf3_on_udp(&C, PIP, 40001, 5201, (const uint8_t *)"9876", 4);
    CHECK(H.nudp == 1 && H.u_pp[0] == 40001 && H.a_pp == 40001 && C.st == S_RUNNING, "the real connect after it is taken");

    fresh(); fr_udp(0);
    srv_open(P_UDP); nb();
    H.udp_fail = 1;
    iperf3_on_udp(&C, PIP, 40000, 5201, (const uint8_t *)"9876", 4);
    CHECK(server_error_sent() && C.fail_reason == IPERF3_FAIL_PROTOCOL && H.arms == 0, "reply refused -> PROTOCOL");
}

static void i9_data_cookie(void)
{
    uint8_t bad[IPERF3_COOKIE_SIZE];
    int pass;
    for (pass = 0; pass < 2; pass++) {
        BW = pass;
        fresh();
        srv_open(P_TCP); nb();
        dfeed(CK, sizeof CK);
        CHECK(C.st == S_SRV_WAIT_STREAM && H.arms == 0, "data bytes before the data connection ignored");
        iperf3_on_data_accept(&C, OTHER);
        CHECK(C.st == S_SRV_WAIT_STREAM, "data connection from another host not taken");
        iperf3_on_data_accept(&C, PIP);
        memcpy(bad, CK, sizeof bad); bad[20] ^= 1;
        dfeed(bad, sizeof bad);
        CHECK(server_error_sent() && drained() && C.fail_reason == IPERF3_FAIL_COOKIE && H.arms == 0
              && last_ev() == IPERF3_EV_JOB_FAILED && C.st == S_IDLE, "wrong cookie byte -> SERVER_ERROR COOKIE (pass %d)", pass);
    }
    BW = 0;
}

static void i10_busy(void)
{
    fresh();
    iperf3_on_ctrl_accept(&C, PIP, 1);
    CHECK(H.nctrl == 1 && H.ctrl[0] == 0xFF, "ACCESS_DENIED is one 0xFF byte");
    CHECK(H.nev == 1 && H.ev[0] == IPERF3_EV_REFUSED_BUSY && C.st == S_IDLE && H.closes == 0,
          "REFUSED_BUSY only; the caller closes the connection");

    fresh(); fr_tcp();
    srv_open(P_TCP); nb(); srv_tcp_running();
    iperf3_on_ctrl_accept(&C, OTHER, 0);
    CHECK(nb() == 0xFF && drained(), "second client refused");
    CHECK(C.st == S_RUNNING && C.peer_ip == PIP && last_ev() == IPERF3_EV_REFUSED_BUSY && H.closes == 0 && H.stops == 0,
          "running test untouched");
    feed1(IPERF3_TEST_END);
    CHECK(nb() == IPERF3_EXCHANGE_RESULTS && H.stops == 1, "running test still completes");
}

static void i11_server_ends(void)
{
    fresh(); fr_tcp();
    srv_open(P_TCP); nb(); srv_tcp_running();
    feed1(IPERF3_CLIENT_TERMINATE);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_PEER_TERMINATED && H.stops == 1 && H.reads == 1
          && H.closes == 1 && drained(), "CLIENT_TERMINATE");

    fresh();
    srv_open(P_TCP); nb();
    feed1(IPERF3_TEST_END);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_PROTOCOL && drained(), "TEST_END before the streams");

    fresh();
    iperf3_on_ctrl_accept(&C, PIP, 0);
    H.now += 10000u; iperf3_poll(&C);
    CHECK(C.st == S_SRV_COOKIE, "no timeout at 10 s");
    H.now += 1u; iperf3_poll(&C);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_TIMEOUT && last_ev() == IPERF3_EV_JOB_FAILED, "cookie timeout");

    fresh(); fr_tcp();
    srv_open(P_TCP); nb(); srv_tcp_running();
    H.now += 20000u; iperf3_poll(&C);
    CHECK(C.st == S_RUNNING, "running: no timeout at -t + 10 s");
    H.now += 1u; iperf3_poll(&C);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_TIMEOUT && H.stops == 1 && H.reads == 1,
          "running timeout stops the fast path");

    fresh(); fr_tcp();
    srv_open(P_TCP); nb(); srv_tcp_running();
    feed1(IPERF3_TEST_END); nb(); feed_json(CLI_RES, -1);
    iperf3_on_ctrl_closed(&C);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_PEER_CLOSED, "peer close before IPERF_DONE");
    H.nev = 0; iperf3_on_ctrl_closed(&C);
    CHECK(H.nev == 0, "close when idle: no event");

    fresh(); fr_tcp();
    srv_open(P_TCP); nb(); srv_tcp_running();
    iperf3_cancel(&C);
    CHECK(nb() == IPERF3_SERVER_TERMINATE && drained() && last_ev() == IPERF3_EV_JOB_CANCELLED
          && C.fail_reason == IPERF3_FAIL_LOCAL_CANCEL && H.stops == 1, "cancel -> SERVER_TERMINATE");

    fresh();
    H.arm_fail = 1;
    srv_open(P_TCP); nb();
    iperf3_on_data_accept(&C, PIP); dfeed(CK, sizeof CK);
    CHECK(server_error_sent() && drained() && C.fail_reason == IPERF3_FAIL_FASTPATH && H.stops == 0,
          "fast path refused -> SERVER_ERROR, no TEST_START");

    fresh();
    H.budget = 0;
    iperf3_on_ctrl_accept(&C, PIP, 0); feed(CK, sizeof CK);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_PROTOCOL && H.nctrl == 0, "control TX refused -> PROTOCOL");
}

/* --------------------------------------------------------------------- client */
static iperf3_params_t prm(int udp, int rev, uint32_t t, uint32_t len, uint64_t bw)
{
    iperf3_params_t p;
    memset(&p, 0, sizeof p);
    p.udp = (uint8_t)udp; p.reverse = (uint8_t)rev; p.time_s = t; p.len = len; p.bandwidth_bps = bw;
    return p;
}

static void cli_start(const iperf3_params_t *p)
{
    CHECK(iperf3_client_start(&C, PIP, 5201, p) == 0, "client start");
    iperf3_on_ctrl_connected(&C);
    CHECK(H.nctrl == IPERF3_COOKIE_SIZE && memcmp(H.ctrl, C.cookie, IPERF3_COOKIE_SIZE) == 0, "cookie sent");
    rd = IPERF3_COOKIE_SIZE;
}

static void cli_to_running(const iperf3_params_t *p)
{
    char js[1024];
    cli_start(p);
    feed1(IPERF3_PARAM_EXCHANGE); next_json(js, sizeof js);
    feed1(IPERF3_CREATE_STREAMS);
    if (p->udp) iperf3_on_udp(&C, PIP, 5201, C.local_port, (const uint8_t *)"6789", 4);
    else iperf3_on_data_connected(&C);
    feed1(IPERF3_TEST_START); feed1(IPERF3_TEST_RUNNING);
    CHECK(C.st == S_RUNNING, "client running, st %d", (int)C.st);
    rd = H.nctrl;
}

static void i12_client(void)
{
    static const char alpha[] = "abcdefghijklmnopqrstuvwxyz234567";
    char js[1024], want[1024];
    int i, okc = 1;
    iperf3_params_t p = prm(0, 0, 10, 0, 0);

    /* TCP, board sends */
    fresh(); fr_tcp();
    CHECK(iperf3_client_start(&C, PIP, 5201, &p) == 0, "start");
    CHECK(H.connects == 1 && H.conn_ip == PIP && H.conn_port == 5201 && C.st == S_CLI_CONNECTING
          && H.nev == 1 && H.ev[0] == IPERF3_EV_JOB_START && H.nctrl == 0, "connecting, JOB_START, nothing sent");
    CHECK(C.local_port >= 49152u, "ephemeral local port %u", (unsigned)C.local_port);
    for (i = 0; i < IPERF3_COOKIE_SIZE - 1; i++) if (!C.cookie[i] || !strchr(alpha, C.cookie[i])) okc = 0;
    CHECK(okc && C.cookie[IPERF3_COOKIE_SIZE - 1] == 0, "cookie: 36 base32 characters + NUL");
    iperf3_on_ctrl_connected(&C);
    CHECK(H.nctrl == IPERF3_COOKIE_SIZE && memcmp(H.ctrl, C.cookie, IPERF3_COOKIE_SIZE) == 0, "cookie on connect");
    rd = IPERF3_COOKIE_SIZE;
    iperf3_on_ctrl_connected(&C);
    CHECK(H.nctrl == IPERF3_COOKIE_SIZE, "a second connected event sends nothing");
    feed1(IPERF3_PARAM_EXCHANGE);
    CHECK(next_json(js, sizeof js) > 0 && json_ok(js), "parameter JSON valid: %s", js);
    CHECK(strstr(js, "\"tcp\":true") && strstr(js, "\"time\":10,") && strstr(js, "\"parallel\":1")
          && strstr(js, "\"len\":131072") && strstr(js, "\"omit\":0") && strstr(js, "\"num\":0")
          && strstr(js, "\"blockcount\":0") && !strstr(js, "reverse") && !strstr(js, "\"udp\""), "parameters: %s", js);
    iperf3_on_data_connected(&C);
    CHECK(H.ndata == 0, "no data cookie before CREATE_STREAMS");
    feed1(IPERF3_CREATE_STREAMS);
    CHECK(H.dconnects == 1 && H.dconn_ip == PIP && H.dconn_port == 5201 && H.nudp == 0, "data connection to the server port");
    iperf3_on_data_connected(&C);
    CHECK(H.ndata == IPERF3_COOKIE_SIZE && memcmp(H.data, C.cookie, IPERF3_COOKIE_SIZE) == 0, "data cookie");
    feed1(IPERF3_TEST_START);
    CHECK(H.arms == 1 && H.mode == IPERF3_FP_TCP_SOURCE && H.a_ip == PIP && H.a_pp == 0 && H.aprm.time_s == 10,
          "armed as TCP source");
    feed1(IPERF3_TEST_RUNNING);
    CHECK(C.st == S_RUNNING && H.nev == 2 && H.ev[1] == IPERF3_EV_JOB_RUNNING, "running");
    H.now += 9999u; iperf3_poll(&C);
    CHECK(H.stops == 0 && drained(), "not ended before -t");
    H.now += 1u; iperf3_poll(&C);
    CHECK(H.stops == 1 && H.reads == 1 && nb() == IPERF3_TEST_END && C.st == S_CLI_WAIT_STATE, "TEST_END at -t");
    feed1(IPERF3_EXCHANGE_RESULTS);
    expect_res(want, 1, 1250000000ull, 7, "0.000000000", 0, 0, "10.000500");
    CHECK(next_json(js, sizeof js) > 0 && strcmp(js, want) == 0, "client results\n  got  %s\n  want %s", js, want);
    CHECK(C.st == S_CLI_RESULT_LEN, "waiting for the server results");
    feed_json(SRV_RES, IPERF3_DISPLAY_RESULTS);
    CHECK(nb() == IPERF3_IPERF_DONE && drained(), "IPERF_DONE");
    CHECK(C.st == S_IDLE && H.nev == 3 && H.ev[2] == IPERF3_EV_JOB_DONE && H.closes == 1 && H.stops == 1
          && C.peer_bytes == 1249000000ull && C.peer_retransmits == -1, "client DONE, server results parsed");

    /* TCP -R: board receives */
    fresh(); p = prm(0, 1, 10, 0, 0);
    cli_start(&p);
    feed1(IPERF3_PARAM_EXCHANGE);
    CHECK(next_json(js, sizeof js) > 0 && strstr(js, "\"reverse\":true"), "-R sent: %s", js);
    feed1(IPERF3_CREATE_STREAMS); iperf3_on_data_connected(&C); feed1(IPERF3_TEST_START);
    CHECK(H.mode == IPERF3_FP_TCP_SINK, "-R: TCP sink");

    /* UDP, board sends */
    fresh(); fr_udp(1); p = prm(1, 0, 5, 1448, 1000000u);
    cli_start(&p);
    feed1(IPERF3_PARAM_EXCHANGE);
    CHECK(next_json(js, sizeof js) > 0 && json_ok(js) && strstr(js, "\"udp\":true") && strstr(js, "\"len\":1448")
          && strstr(js, "\"bandwidth\":1000000") && !strstr(js, "\"tcp\""), "UDP parameters: %s", js);
    feed1(IPERF3_CREATE_STREAMS);
    CHECK(H.nudp == 1 && H.u_ip[0] == PIP && H.u_pp[0] == 5201 && H.u_lp[0] == C.local_port
          && memcmp(H.u_b[0], "9876", 4) == 0 && H.dconnects == 0 && C.st == S_CLI_UDP_WAIT_REPLY, "UDP connect \"9876\"");
    iperf3_on_udp(&C, OTHER, 5201, C.local_port, (const uint8_t *)"6789", 4);
    CHECK(C.st == S_CLI_UDP_WAIT_REPLY, "reply from another host ignored");
    iperf3_on_udp(&C, PIP, 5201, C.local_port, (const uint8_t *)"6789", 4);
    CHECK(C.st == S_CLI_WAIT_STATE, "reply taken");
    feed1(IPERF3_TEST_START);
    CHECK(H.arms == 1 && H.mode == IPERF3_FP_UDP_SOURCE && H.a_pp == 5201 && H.a_lp == C.local_port
          && H.aprm.bandwidth_bps == 1000000u, "armed as UDP source");
    feed1(IPERF3_TEST_RUNNING);
    H.now += 5000u; iperf3_poll(&C);
    CHECK(nb() == IPERF3_TEST_END, "UDP TEST_END at -t");
    feed1(IPERF3_EXCHANGE_RESULTS);
    expect_res(want, 0, 1448000ull, -1, "0.000000000", 0, 1000, "5.000000");
    CHECK(next_json(js, sizeof js) > 0 && strcmp(js, want) == 0, "UDP client results\n  got  %s\n  want %s", js, want);
    feed_json(SRV_RES, IPERF3_DISPLAY_RESULTS);
    CHECK(nb() == IPERF3_IPERF_DONE && last_ev() == IPERF3_EV_JOB_DONE, "UDP client DONE");

    /* UDP reply variants */
    fresh(); p = prm(1, 0, 5, 1448, 1000000u);
    cli_start(&p); feed1(IPERF3_PARAM_EXCHANGE); feed1(IPERF3_CREATE_STREAMS);
    { static const uint8_t leg[4] = { 0xB1, 0x68, 0xDE, 0x3A };
      iperf3_on_udp(&C, PIP, 5201, C.local_port, leg, 4); }
    CHECK(C.st == S_CLI_WAIT_STATE, "legacy reply accepted");

    fresh(); p = prm(1, 0, 5, 1448, 1000000u);
    cli_start(&p); feed1(IPERF3_PARAM_EXCHANGE); feed1(IPERF3_CREATE_STREAMS);
    iperf3_on_udp(&C, PIP, 5201, C.local_port, (const uint8_t *)"1234", 4);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_PROTOCOL, "wrong reply -> PROTOCOL");

    fresh(); p = prm(1, 0, 5, 1448, 1000000u);
    cli_start(&p); feed1(IPERF3_PARAM_EXCHANGE); feed1(IPERF3_CREATE_STREAMS);
    feed1(IPERF3_TEST_START); feed1(IPERF3_TEST_RUNNING);
    CHECK(H.arms == 1 && C.st == S_RUNNING, "TEST_START before the UDP reply (other path) tolerated");
    iperf3_on_udp(&C, PIP, 5201, C.local_port, (const uint8_t *)"6789", 4);
    CHECK(C.st == S_RUNNING, "late reply ignored");

    fresh(); p = prm(1, 0, 5, 1448, 1000000u);
    cli_start(&p); feed1(IPERF3_PARAM_EXCHANGE);
    H.udp_fail = 1; feed1(IPERF3_CREATE_STREAMS);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_PROTOCOL, "UDP connect refused -> PROTOCOL");

    fresh(); p = prm(0, 0, 10, 0, 0);
    H.arm_fail = 1;
    cli_start(&p); feed1(IPERF3_PARAM_EXCHANGE); feed1(IPERF3_CREATE_STREAMS); iperf3_on_data_connected(&C);
    feed1(IPERF3_TEST_START);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_FASTPATH && H.closes == 1, "fast path refused -> FASTPATH");
}

static void i13_client_order(void)
{
    char js[1024];
    int i;
    iperf3_params_t p = prm(0, 0, 10, 0, 0);

    fresh(); fr_tcp(); cli_to_running(&p);
    feed1(IPERF3_DISPLAY_RESULTS);
    CHECK(C.st == S_IDLE && last_ev() == IPERF3_EV_JOB_FAILED && C.fail_reason == IPERF3_FAIL_PROTOCOL && drained(),
          "DISPLAY_RESULTS without results -> PROTOCOL, not DONE");

    fresh(); fr_tcp(); cli_to_running(&p);
    H.now += 3000u;
    feed1(IPERF3_EXCHANGE_RESULTS);                     /* the server ended the test first */
    CHECK(H.stops == 1 && H.reads == 1, "fast path stopped before our results");
    CHECK(next_json(js, sizeof js) > 0 && strstr(js, "\"bytes\":1250000000,"), "results carry the counters: %s", js);
    CHECK(C.st == S_CLI_RESULT_LEN, "waiting for the server results");
    H.now += 7000u; iperf3_poll(&C);
    CHECK(drained() && H.stops == 1, "no TEST_END after the server ended the test");

    fresh(); cli_start(&p);
    feed1(IPERF3_PARAM_EXCHANGE); next_json(js, sizeof js);
    feed1(IPERF3_CREATE_STREAMS); iperf3_on_data_connected(&C);
    feed1(IPERF3_TEST_RUNNING);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_PROTOCOL && H.arms == 0, "TEST_RUNNING before TEST_START");

    fresh(); cli_start(&p);
    feed1(IPERF3_PARAM_EXCHANGE); next_json(js, sizeof js);
    feed1(IPERF3_PARAM_EXCHANGE);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_PROTOCOL && drained(), "second PARAM_EXCHANGE");

    fresh(); cli_start(&p);
    feed1(0xFF);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_ACCESS_DENIED && last_ev() == IPERF3_EV_JOB_FAILED, "ACCESS_DENIED");

    fresh(); cli_start(&p);
    feed1(0xFE);
    for (i = 0; i < 7; i++) feed1(0);
    CHECK(C.st == S_CLI_ERR_CODES, "SERVER_ERROR: reading the 8 code bytes");
    feed1(0);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_SERVER_ERROR, "SERVER_ERROR after its codes");

    fresh(); fr_tcp(); cli_to_running(&p);
    feed1(IPERF3_SERVER_TERMINATE);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_PEER_TERMINATED && H.stops == 1, "SERVER_TERMINATE");

    fresh(); cli_start(&p);
    feed1(77);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_PROTOCOL, "unknown state byte");

    fresh();
    CHECK(iperf3_client_start(&C, PIP, 5201, &p) == 0, "start");
    H.now += 10001u; iperf3_poll(&C);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_TIMEOUT, "connect timeout");

    fresh(); fr_tcp(); cli_to_running(&p);
    H.now += 10000u; iperf3_poll(&C); nb();
    H.now += 10000u; iperf3_poll(&C);
    CHECK(C.st == S_CLI_WAIT_STATE, "no timeout at 10 s after TEST_END");
    H.now += 1u; iperf3_poll(&C);
    CHECK(C.st == S_IDLE && C.fail_reason == IPERF3_FAIL_TIMEOUT && H.stops == 1, "EXCHANGE_RESULTS timeout");
}

static void i14_client_start(void)
{
    iperf3_params_t p;
    p = prm(0, 0, 0, 0, 0);     fresh(); CHECK(iperf3_client_start(&C, PIP, 5201, &p) < 0 && H.connects == 0 && H.nev == 0, "-t 0");
    p = prm(0, 0, 601, 0, 0);   fresh(); CHECK(iperf3_client_start(&C, PIP, 5201, &p) < 0 && H.connects == 0, "-t 601");
    p = prm(1, 0, 5, 15, 0);    fresh(); CHECK(iperf3_client_start(&C, PIP, 5201, &p) < 0 && H.connects == 0, "UDP -l 15");
    p = prm(1, 0, 5, 1473, 0);  fresh(); CHECK(iperf3_client_start(&C, PIP, 5201, &p) < 0 && H.connects == 0, "UDP -l 1473");

    p = prm(0, 0, 10, 0, 0);
    fresh(); H.connect_fail = 1;
    CHECK(iperf3_client_start(&C, PIP, 5201, &p) < 0 && C.st == S_IDLE && H.nev == 0, "connect refused");

    fresh();
    CHECK(iperf3_client_start(&C, PIP, 5201, &p) == 0 && iperf3_client_start(&C, PIP, 5201, &p) < 0
          && H.connects == 1, "busy");
    iperf3_cancel(&C);
    CHECK(H.nctrl == 0 && C.st == S_IDLE && last_ev() == IPERF3_EV_JOB_CANCELLED && C.fail_reason == IPERF3_FAIL_LOCAL_CANCEL
          && H.closes == 1, "cancel while connecting sends nothing");

    fresh(); fr_tcp(); cli_to_running(&p);
    iperf3_cancel(&C);
    CHECK(nb() == IPERF3_CLIENT_TERMINATE && drained() && H.stops == 1 && last_ev() == IPERF3_EV_JOB_CANCELLED,
          "cancel while running -> CLIENT_TERMINATE");
    H.nev = 0; iperf3_cancel(&C);
    CHECK(H.nev == 0 && drained(), "cancel when idle does nothing");
}

static void i15_clean_start(void)
{
    fresh(); fr_tcp();
    run_srv_tcp(0);
    CHECK(C.peer_bytes != 0, "previous job left peer results");
    refused(TCPJ("0", "10", "0", "0", "2", ""), "setup");      /* leaves fail_reason UNSUPPORTED */
    C.peer_bytes = 123; C.peer_retransmits = 5;
    iperf3_on_ctrl_accept(&C, PIP, 0);
    CHECK(C.fail_reason == IPERF3_FAIL_NONE && C.peer_bytes == 0 && C.peer_retransmits == -1 && C.prm.time_s == 0,
          "server job starts clean");
    iperf3_cancel(&C);
    {
        iperf3_params_t p = prm(0, 0, 10, 0, 0);
        C.peer_bytes = 123;
        CHECK(iperf3_client_start(&C, PIP, 5201, &p) == 0 && C.fail_reason == IPERF3_FAIL_NONE && C.peer_bytes == 0
              && C.peer_retransmits == -1, "client job starts clean");
    }
}

int main(void)
{
    i1_i2_i3_server_tcp(); i4_server_udp(); i5_profile(); i6_wrapping_numbers(); i7_framing();
    i8_udp_connect(); i9_data_cookie(); i10_busy(); i11_server_ends(); i12_client(); i13_client_order();
    i14_client_start(); i15_clean_start();
    printf("test_iperf3: %d checks, %d failures -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
