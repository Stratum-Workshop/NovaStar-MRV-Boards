/* MRV308_Rebuild - host unit tests for fw/jobs.c: the glue between iperf3_ctrl.c, the FPGA
 * registers (fast path, ping engine, TCP slots 6/7, UDP mailbox) and the journal (LOG-01).
 * STATUS: written offline 2026-12-04, not compiled, not run. Plain C99, no framework:
 *   gcc -std=c99 -Wall -Wextra -O1 -I.. test_jobs.c ../jobs.c ../iperf3_ctrl.c ../journal.c \
 *       ../jrec.c ../jsonw.c -o test_jobs && ./test_jobs
 * (fw/test/run_tests.ps1 does this with gcc, clang or MSVC). Exit code 0 = all pass.
 *
 * The real jobs.c, iperf3_ctrl.c, journal.c, jrec.c and jsonw.c run against models: a
 * byte-addressed FPGA register file (fast-path stop sets STATE 3, the ping engine keeps a
 * result FIFO), TCP slots with RX queues / TX capture / a command log, the UDP mailbox, a
 * NOR Flash holding both journal rings, a clock, and an SNTP that is always synced
 * (UTC = UTC0 + board time). Register layouts are those of fpga_link.h and the REGISTER MAP
 * of rtl/mrv308_rebuild_top.v; the RTL itself is not run here.
 *
 *  G1  server TCP end to end through the slots: PARAM_EXCHANGE committed on slot 6,
 *      data_expect and the mailbox port set at JOB_START, every fast-path register written by
 *      the arm (MAC, IP, ports, SND/RCV, MSS/window, WS flags, rate, window cap, max time,
 *      SEC0, handoff, enable), 40 one-second samples across the 2^32 byte wrap, a checkpoint
 *      every 10, stop -> SND_MAX/RCV_NXT handed back + RESUME, results with the final total,
 *      the last partial second kept as sample 41, data slot closed, listen/mailbox released,
 *      the journal record and both pages of /api/journal/ivl
 *  G2  start_utc and start_mono of a throughput job name the same instant (the data start)
 *  G3  client TCP end to end: control from ic.local_port, data from the next port, cookie on
 *      both, TCP source, TEST_END at -t, the 10th second sampled at the stop, record
 *  G4  ping: engine registers, RTT min/mean/max, lost, record (local port 0); the last reply
 *      pushed between the FIFO drain and the BUSY read is counted; watchdog -> FAILED
 *      timeout with STOP; parameter limits; cancel; a checkpoint every 10 s by time
 *  G5  a control connection while a job runs is refused (0xFF + close) and the job is kept:
 *      during a ping and during a running iperf3 test
 *  G6  the data slot is released at the end of a job: ABORT after cancel or a cookie
 *      mismatch, nothing once the peer reset it, ABORT for a stray data connection
 *  G7  server UDP: mailbox port, connect reply through the mailbox, UDP sink registers
 *      (64-bit flag, length, Q16 rate, no TCP handoff), UDP results, record, ports released
 *  G8  client start: invalid parameters change nothing (last job kept, no id used), a
 *      refused control connection is a FAILED job in the journal, busy -> -1, UDP client
 *      mailbox port, cancel before the connection sends nothing
 *  G9  journal paging: newest first, BOOT records skipped, cursor continues, end reached */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "jobs.h"
#include "fpga_link.h"
#include "telemetry.h"
#include "spiflash.h"
#include "hal.h"
#include "store.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define PIP      0xC0A80164u                  /* 192.168.1.100, the peer */
#define OTHER    0xC0A80165u
#define BOARD_IP 0xC0A80132u
#define UTC0     1796300000000000LL           /* 2026-12-03, us */
static const uint8_t MAC[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };

/* ===================================================================== models */
static uint8_t  R[0x2000];                    /* FPGA register file, big-endian words */
static uint32_t NOW;                          /* hal_ms */
static int      model_err;

static uint8_t  FL[0x60000];                  /* Flash 0x390000-0x3EFFFF: both journal rings */
#define FL_BASE 0x390000u

static struct { uint8_t rx[2048]; size_t rn, rp; uint8_t tx[4096]; size_t tn, tr; int commits; } SL[NSLOTS];
static struct { unsigned slot, code; } CMD[256];
static int ncmd;
static struct { unsigned slot; uint32_t ip; uint16_t port, lport; } CN[16];
static int ncn, connect_fail;
static struct { uint32_t ip, snd, rcv; uint16_t pp, lp, wnd, mss; uint8_t pws, ours; } SEL[NSLOTS];
static struct { uint32_t ip; uint16_t pp, lp; uint8_t b[16]; size_t n; } MT[8];
static int nmt;
static uint16_t mbx_a, mbx_b;
static uint32_t pq[32]; static int pqn;       /* ping result FIFO */
static int race; static uint32_t race_rtt;    /* push a result + clear BUSY when SENT is read */
static int ping_go, ping_stop, fp_stop_writes;

telemetry_t tm;
uint8_t store_page[256];
static sntp_t NTP;

static void setbe(uint16_t a, uint64_t v, int n) { int i; for (i = n - 1; i >= 0; i--) { R[a + i] = (uint8_t)v; v >>= 8; } }
static uint32_t be32at(uint16_t a) { return ((uint32_t)R[a] << 24) | ((uint32_t)R[a + 1] << 16) | ((uint32_t)R[a + 2] << 8) | R[a + 3]; }

static void ping_sync(void)
{
    R[FR_PING_RES] = (uint8_t)pqn; R[FR_PING_RES + 1] = 0;
    setbe(FR_PING_RTT, pqn ? pq[0] : 0u, 4);
}

static void wr_hook(uint16_t a)
{
    switch (a) {
    case FR_FP_STOP:   fp_stop_writes++; R[FR_FP_STATE] = 3; break;   /* drained at once */
    case FR_PING_GO:   ping_go++; R[FR_PING_BUSY] = 1; break;
    case FR_PING_STOP: ping_stop++; R[FR_PING_BUSY] = 0; break;
    case FR_PING_POP:  if (pqn) { memmove(pq, pq + 1, (size_t)(pqn - 1) * sizeof pq[0]); pqn--; } ping_sync(); break;
    default: break;
    }
}

void fpga_read(uint16_t addr, uint8_t *buf, size_t n)
{
    if ((size_t)addr + n > sizeof R) { model_err++; memset(buf, 0, n); return; }
    memcpy(buf, &R[addr], n);
    if (race && addr == FR_PING_SENT) {       /* the engine finishes right now */
        pq[pqn++] = race_rtt; R[FR_PING_BUSY] = 0; race = 0; ping_sync();
    }
}
void fpga_write(uint16_t addr, const uint8_t *buf, size_t n)
{
    size_t i;
    if ((size_t)addr + n > sizeof R) { model_err++; return; }
    memcpy(&R[addr], buf, n);
    for (i = 0; i < n; i++) wr_hook((uint16_t)(addr + i));
}
uint8_t  fpga_rd8(uint16_t a)  { uint8_t b; fpga_read(a, &b, 1); return b; }
uint16_t fpga_rd16(uint16_t a) { uint8_t b[2]; fpga_read(a, b, 2); return (uint16_t)((b[0] << 8) | b[1]); }
uint32_t fpga_rd32(uint16_t a) { uint8_t b[4]; fpga_read(a, b, 4); return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3]; }
uint64_t fpga_rd64(uint16_t a) { uint8_t b[8]; uint64_t v = 0; int i; fpga_read(a, b, 8); for (i = 0; i < 8; i++) v = (v << 8) | b[i]; return v; }
void fpga_wr8(uint16_t a, uint8_t v)   { fpga_write(a, &v, 1); }
void fpga_wr16(uint16_t a, uint16_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; fpga_write(a, b, 2); }
void fpga_wr32(uint16_t a, uint32_t v) { uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v }; fpga_write(a, b, 4); }

size_t netif_rx(unsigned s, uint8_t *b, size_t n)
{
    if (SL[s].rp + n > SL[s].rn) { model_err++; n = SL[s].rn - SL[s].rp; }
    memcpy(b, &SL[s].rx[SL[s].rp], n); SL[s].rp += n;
    return n;
}
size_t netif_tx(unsigned s, const uint8_t *b, size_t n)
{
    if (SL[s].tn + n > sizeof SL[s].tx) { model_err++; return 0; }
    memcpy(&SL[s].tx[SL[s].tn], b, n); SL[s].tn += n;
    return n;
}
void netif_commit(unsigned s) { SL[s].commits++; }
int  netif_cmd(unsigned s, unsigned code) { if (ncmd < 256) { CMD[ncmd].slot = s; CMD[ncmd].code = code; ncmd++; } return 0; }
int  netif_connect(unsigned s, uint32_t ip, uint16_t port, uint16_t lport)
{
    if (ncn < 16) { CN[ncn].slot = s; CN[ncn].ip = ip; CN[ncn].port = port; CN[ncn].lport = lport; ncn++; }
    return connect_fail ? -1 : 0;
}
void netif_select(unsigned s, uint32_t *ip, uint16_t *pp, uint16_t *lp, uint32_t *snd, uint32_t *rcv,
                  uint16_t *wnd, uint8_t *pws, uint16_t *mss, uint8_t *ours)
{
    *ip = SEL[s].ip; *pp = SEL[s].pp; *lp = SEL[s].lp; *snd = SEL[s].snd; *rcv = SEL[s].rcv;
    *wnd = SEL[s].wnd; *pws = SEL[s].pws; *mss = SEL[s].mss; *ours = SEL[s].ours;
}
int mbx_tx(uint32_t ip, uint16_t pp, uint16_t lp, const uint8_t *b, size_t n)
{
    if (nmt < 8 && n <= 16) { MT[nmt].ip = ip; MT[nmt].pp = pp; MT[nmt].lp = lp; memcpy(MT[nmt].b, b, n); MT[nmt].n = n; }
    nmt++;
    return 0;
}
void mbx_ports(uint16_t a, uint16_t b) { mbx_a = a; mbx_b = b; }

int spiflash_read(uint32_t a, void *d, size_t n)
{
    if (a < FL_BASE || a + n > FL_BASE + sizeof FL) { memset(d, 0xFF, n); return 0; }
    memcpy(d, &FL[a - FL_BASE], n);
    return 0;
}
int spiflash_program(uint32_t a, const void *s, size_t n)
{
    const uint8_t *p = (const uint8_t *)s; size_t i;
    if (a < FL_BASE || a + n > FL_BASE + sizeof FL || n > 256) { model_err++; return -1; }
    for (i = 0; i < n; i++) FL[a - FL_BASE + i] &= p[i];          /* NOR: 1 -> 0 only */
    return 0;
}
int spiflash_erase4k(uint32_t a)
{
    if (a % 4096u || a < FL_BASE || a + 4096u > FL_BASE + sizeof FL) { model_err++; return -1; }
    memset(&FL[a - FL_BASE], 0xFF, 4096);
    return 0;
}

uint32_t hal_ms(void) { return NOW; }
uint32_t hal_reset_flags(void) { return 0x10u; }
void     hal_uid(uint32_t u[3]) { u[0] = 0x11111111u; u[1] = 0x22222222u; u[2] = 0x33333333u; }
void     hal_wdt_kick(void) { }
uint8_t  hal_cpu_busy_pct(void) { return 12; }
uint64_t board_us(void) { return (uint64_t)NOW * 1000u + 7000000u; }
sntp_state_t sntp_status(const sntp_t *s, uint64_t now_mono_us, int64_t *utc_us, uint32_t *uncert_us)
{ (void)s; *utc_us = UTC0 + (int64_t)now_mono_us; *uncert_us = 1000; return SNTP_SYNCED; }

/* ===================================================================== test helpers */
static void fresh(void)
{
    unsigned i;
    memset(R, 0, sizeof R); memset(FL, 0xFF, sizeof FL); memset(SL, 0, sizeof SL); memset(SEL, 0, sizeof SEL);
    memset(CMD, 0, sizeof CMD); memset(CN, 0, sizeof CN); memset(MT, 0, sizeof MT);
    NOW = 1000; model_err = 0; ncmd = ncn = nmt = 0; connect_fail = 0;
    mbx_a = mbx_b = 0; pqn = 0; race = 0; ping_go = ping_stop = fp_stop_writes = 0;
    R[FR_FP_SEEN_MAC] = 1; memcpy(&R[FR_FP_SEEN_MAC + 2], MAC, 6);   /* {VALID, 0, MAC[47:32]}, MAC[31:0] */
    for (i = 6; i < 8; i++) setbe((uint16_t)(FR_TCP_SLOT(i) + 4), 1024u, 2);
    SEL[6].ip = PIP; SEL[6].pp = 50000; SEL[6].lp = 5201;
    SEL[7].ip = PIP; SEL[7].pp = 50001; SEL[7].lp = 5201; SEL[7].snd = 1000; SEL[7].rcv = 2000;
    SEL[7].wnd = 65535; SEL[7].mss = 1460; SEL[7].pws = 7; SEL[7].ours = 1;
    memset(&tm, 0, sizeof tm);
    tm.ip = BOARD_IP; tm.speed = 2; tm.fdx = 1; tm.build_id = 0x00010203u;
    for (i = 0; i < 25; i++) tm.c[i].total = 1000u + i;
    jobs_journal_mount();
    jobs_init(0, &NTP);
}

/* one main-loop pass: slot `slot` shows flags/state and has n new RX bytes */
static void pollx(unsigned slot, uint8_t flags, const void *rx, size_t n, uint8_t state)
{
    slot_status_t st[NSLOTS];
    if (SL[slot].rp == SL[slot].rn) SL[slot].rp = SL[slot].rn = 0;
    if (n) { memcpy(&SL[slot].rx[SL[slot].rn], rx, n); SL[slot].rn += n; }
    memset(st, 0, sizeof st);
    st[slot].flags = flags; st[slot].state = state;
    st[slot].rx_avail = (uint16_t)(SL[slot].rn - SL[slot].rp); st[slot].tx_free = 1024;
    jobs_poll(st);
}
static void idle_poll(void) { pollx(0, 0, NULL, 0, 0); }
static void rx1(unsigned s, int v) { uint8_t b = (uint8_t)v; pollx(s, 0, &b, 1, TCP_ST_EST); }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void rx_json(unsigned s, const char *js, int tail)
{
    static uint8_t b[1024];
    size_t n = strlen(js), t = 4 + n;
    put32(b, (uint32_t)n); memcpy(&b[4], js, n);
    if (tail >= 0) b[t++] = (uint8_t)tail;
    pollx(s, 0, b, t, TCP_ST_EST);
}

static int txb(unsigned s) { return SL[s].tr < SL[s].tn ? SL[s].tx[SL[s].tr++] : -1; }
static int tx_json(unsigned s, char *out, size_t cap)
{
    uint32_t n; const uint8_t *p = &SL[s].tx[SL[s].tr];
    out[0] = 0;
    if (SL[s].tn - SL[s].tr < 4) return -1;
    n = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    if ((size_t)n + 1 > cap || SL[s].tn - SL[s].tr - 4 < n) return -1;
    memcpy(out, p + 4, n); out[n] = 0; SL[s].tr += 4 + n;
    return (int)n;
}
static int cmd_count(unsigned slot, unsigned code)
{ int i, k = 0; for (i = 0; i < ncmd && i < 256; i++) if (CMD[i].slot == slot && CMD[i].code == code) k++; return k; }
static int cmd_first(unsigned slot, unsigned code)
{ int i; for (i = 0; i < ncmd && i < 256; i++) if (CMD[i].slot == slot && CMD[i].code == code) return i; return -1; }
static int cmds_on(unsigned slot) { int i, k = 0; for (i = 0; i < ncmd && i < 256; i++) if (CMD[i].slot == slot) k++; return k; }

static int count_recs(uint32_t base, uint32_t sectors, unsigned type)
{
    uint32_t i; int n = 0;
    for (i = 0; i < sectors * 16u; i++) {
        const uint8_t *r = &FL[base - FL_BASE + i * 256u];
        if (memcmp(r, "MRJL", 4) == 0 && (unsigned)(r[12] | (r[13] << 8)) == type) n++;
    }
    return n;
}
static int count_det(void) { return count_recs(PART_JDET, JDET_SECTORS, JR_T_CHECKPOINT); }

/* ---- rendering and reading JSON */
static char J[1600];
static const char *cur(void) { jw_t w; jw_init(&w, J, 1177); jobs_render_current(&w); return J; }
static const char *rec(uint32_t seq)
{ jw_t w; jw_init(&w, J, 1177); if (jobs_render_journal_rec(&w, seq)) strcpy(J, "{}"); return J; }
static uint32_t newest_seq(void)
{
    jw_t w; const char *p;
    jw_init(&w, J, 1177); (void)jobs_render_journal(&w, 0, 1);
    p = strstr(J, "[[");
    return p ? (uint32_t)strtoul(p + 2, NULL, 10) : 0u;
}
static long long num(const char *js, const char *key)
{
    char k[64]; const char *p;
    sprintf(k, "\"%s\":", key);
    p = strstr(js, k);
    if (!p) return -999999999LL;
    p += strlen(k);
    if (*p == 'n') return -888888888LL;                     /* null */
    return strtoll(p, NULL, 10);
}
static int str_is(const char *js, const char *key, const char *v)
{ char k[128]; sprintf(k, "\"%s\":\"%s\"", key, v); return strstr(js, k) != NULL; }
static int count_sub(const char *s, const char *t)
{ int n = 0; size_t l = strlen(t); while ((s = strstr(s, t)) != NULL) { n++; s += l; } return n; }
static int row_ids(const char *js, uint32_t *ids, int max)   /* 2nd column of each journal row */
{
    int n = 0; const char *p = js; char *e;
    while (n < max && (p = strchr(p + 1, '[')) != NULL)
        if (p[1] >= '0' && p[1] <= '9') { (void)strtoul(p + 1, &e, 10); if (*e == ',') ids[n++] = (uint32_t)strtoul(e + 1, NULL, 10); }
    return n;
}

/* JSON validator */
static const char *jv_ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++; return p; }
static const char *jv_str(const char *p)
{
    if (*p != '"') return NULL;
    for (p++; *p && *p != '"'; p++) { if ((unsigned char)*p < 0x20) return NULL; if (*p == '\\' && !*++p) return NULL; }
    return *p == '"' ? p + 1 : NULL;
}
static const char *jv_num(const char *p)
{
    const char *s;
    if (*p == '-') p++;
    if (*p == '0') p++; else if (*p >= '1' && *p <= '9') while (*p >= '0' && *p <= '9') p++; else return NULL;
    if (*p == '.') { s = ++p; while (*p >= '0' && *p <= '9') p++; if (p == s) return NULL; }
    return p;
}
static const char *jv_val(const char *p, int d)
{
    if (d > 8) return NULL;
    p = jv_ws(p);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']'; int obj = *p == '{';
        p = jv_ws(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (obj) { if (!(p = jv_str(p))) return NULL; p = jv_ws(p); if (*p != ':') return NULL; p++; }
            if (!(p = jv_val(p, d + 1))) return NULL;
            p = jv_ws(p);
            if (*p == ',') { p = jv_ws(p + 1); continue; }
            return *p == close ? p + 1 : NULL;
        }
    }
    if (*p == '"') return jv_str(p);
    if (strncmp(p, "true", 4) == 0 || strncmp(p, "null", 4) == 0) return p + 4;
    if (strncmp(p, "false", 5) == 0) return p + 5;
    return jv_num(p);
}
static int json_ok(const char *s) { const char *e = jv_val(s, 0); return e && *jv_ws(e) == 0; }

/* ---- fixtures */
static const uint8_t CK[IPERF3_COOKIE_SIZE] = "abcdefghijklmnopqrstuvwxyz234567abcd";
static const char P_TCP40[] = "{\"tcp\":true,\"omit\":0,\"time\":40,\"num\":0,\"blockcount\":0,\"parallel\":1,"
                              "\"len\":100000,\"pacing_timer\":1000,\"client_version\":\"3.16\"}";
static const char P_UDP[] = "{\"udp\":true,\"omit\":0,\"time\":5,\"num\":0,\"blockcount\":0,\"parallel\":1,\"len\":1448,"
                            "\"bandwidth\":1048576,\"pacing_timer\":1000,\"udp_counters_64bit\":true,\"client_version\":\"3.16\"}";
static const char CLI_RES[] =
    "{\"cpu_util_total\":1.5,\"cpu_util_user\":0.5,\"cpu_util_system\":1.0,\"sender_has_retransmits\":1,"
    "\"streams\":[{\"id\":1,\"bytes\":1176000000,\"retransmits\":3,\"jitter\":0,\"errors\":0,\"omitted_errors\":0,"
    "\"packets\":0,\"omitted_packets\":0,\"start_time\":0,\"end_time\":10.000123}]}";
static const char SRV_RES[] =
    "{\"cpu_util_total\":2.0,\"cpu_util_user\":1.0,\"cpu_util_system\":1.0,\"sender_has_retransmits\":0,"
    "\"streams\":[{\"id\":1,\"bytes\":999000000,\"retransmits\":-1,\"jitter\":0,\"errors\":0,\"omitted_errors\":0,"
    "\"packets\":0,\"omitted_packets\":0,\"start_time\":0,\"end_time\":10.000200}]}";
static const uint8_t DONE_B[1] = { IPERF3_IPERF_DONE };

static iperf3_params_t prm(int udp, uint32_t t, uint32_t len)
{
    iperf3_params_t p; memset(&p, 0, sizeof p);
    p.udp = (uint8_t)udp; p.time_s = t; p.len = len; p.bandwidth_bps = udp ? 1000000u : 0u;
    return p;
}

/* server: control connection, cookie, parameters, data connection + cookie -> running */
static void srv_running(const char *params)
{
    pollx(6, TCP_F_CONN, NULL, 0, TCP_ST_EST);
    pollx(6, 0, CK, sizeof CK, TCP_ST_EST);
    rx_json(6, params, -1);
    pollx(7, TCP_F_CONN, CK, sizeof CK, TCP_ST_EST);
    CHECK(strstr(cur(), "\"state\":\"running\"") != NULL, "server test running: %s", J);
    SL[6].tr = SL[6].tn;
}

/* a 1-echo ping that completes on the next poll */
static uint32_t ping_done(uint32_t rtt)
{
    uint32_t id;
    CHECK(jobs_start_ping(PIP, 1, 56, 100, 1000, 5) == 0, "ping start");
    id = (uint32_t)num(cur(), "id");
    pq[0] = rtt; pqn = 1; ping_sync(); setbe(FR_PING_SENT, (1u << 16) | 1u, 4); R[FR_PING_BUSY] = 0;
    idle_poll();
    CHECK(strstr(cur(), "\"state\":\"done\"") != NULL, "ping done: %s", J);
    return id;
}

/* ===================================================================== tests */
static void g1_g2_server_tcp(void)
{
    static char js[1600];
    jw_t w; uint32_t seq; int k; const char *r;
    static const uint8_t fin[1] = { IPERF3_TEST_END };
    fresh();
    NOW = 1000;
    pollx(6, TCP_F_CONN, NULL, 0, TCP_ST_EST);
    CHECK(jobs_busy() && str_is(cur(), "kind", "iperf3-server") && str_is(J, "state", "starting")
          && str_is(J, "peer", "192.168.1.100") && num(J, "init") == 0, "server job begun: %s", J);
    NOW = 1200; pollx(6, 0, CK, sizeof CK, TCP_ST_EST);
    CHECK(txb(6) == IPERF3_PARAM_EXCHANGE && SL[6].commits == 1, "PARAM_EXCHANGE sent and committed");
    NOW = 1400; rx_json(6, P_TCP40, -1);
    CHECK(txb(6) == IPERF3_CREATE_STREAMS, "CREATE_STREAMS");
    CHECK(R[FR_TCP_LISTEN] == 0x07 && mbx_a == MBX_NTP_PORT && mbx_b == 5201, "data_expect on, UDP 5201 to the mailbox");
    CHECK(num(cur(), "time_s") == 40 && str_is(J, "dir", "peer->board") && str_is(J, "proto", "tcp"), "job parameters: %s", J);

    NOW = 3000;
    pollx(7, TCP_F_CONN, CK, sizeof CK, TCP_ST_EST);
    CHECK(txb(6) == IPERF3_TEST_START && txb(6) == IPERF3_TEST_RUNNING, "TEST_START, TEST_RUNNING");
    CHECK(R[FR_FP_MODE] == IPERF3_FP_TCP_SINK && R[FR_FP_MODE + 1] == 1 && R[FR_FP_MODE + 2] == 7 && R[FR_FP_MODE + 3] == 0,
          "FP_MODE {sink, OUR_WS, peer WS 7, 0}: %02X %02X %02X", R[FR_FP_MODE], R[FR_FP_MODE + 1], R[FR_FP_MODE + 2]);
    CHECK(memcmp(&R[FR_FP_PEER_MAC], MAC, 6) == 0 && be32at(FR_FP_PEER_IP) == PIP, "peer MAC from SEEN_MAC, peer IP");
    CHECK(be32at(FR_FP_PORTS) == ((5201u << 16) | 50001u) && be32at(FR_FP_SND) == 1000u && be32at(FR_FP_RCV) == 2000u
          && be32at(FR_FP_MSS_WND) == ((1460u << 16) | 65535u), "ports, SND/RCV, MSS/window from the data slot");
    CHECK(be32at(FR_FP_UDP_LEN) == 0 && be32at(FR_FP_RATE) == 0 && be32at(FR_FP_WIN_CAP) == 262144u
          && be32at(FR_FP_MAX_MS) == 50000u, "TCP: UDP length 0 (was -l << 16 = %u), unlimited, cap, -t + 10 s",
          (unsigned)(100000u << 16));
    CHECK(be32at(FR_FP_SEC0) == (uint32_t)((UTC0 + 10000000LL) / 1000000LL), "SEC0 = UTC seconds at the arm");
    CHECK(cmd_count(7, TCP_CMD_FP_HANDOFF) == 1 && R[FR_FP_ENABLE] == 1, "handoff, enable");
    CHECK(str_is(cur(), "state", "running") && count_det() == 1, "running, start checkpoint written");

    for (k = 1; k <= 40; k++) {                 /* 117 MB/s: the low word wraps at sample 37 */
        setbe(FR_FP_RX_PAY, (uint64_t)k * 117000000u, 8);
        NOW = 3000u + 1000u * (uint32_t)k;
        idle_poll();
    }
    cur();
    CHECK(num(J, "ivl_n") == 40 && num(J, "ivl_b") == 117000000 && num(J, "bytes") == 4680000000LL,
          "40 samples, last 117000000, live total: %s", J);
    CHECK(strlen(J) <= 260 && json_ok(J), "current job <= 260 B and valid (%u)", (unsigned)strlen(J));
    CHECK(count_det() == 5, "checkpoint every 10 samples (5 records, got %d)", count_det());

    NOW = 43500;
    setbe(FR_FP_RX_PAY, 4730000000ull, 8); setbe(FR_FP_SND_MAX, 5555u, 4); setbe(FR_FP_RCV_NXT, 7777u, 4);
    setbe(FR_FP_STATS + 4, 9u, 4);
    pollx(6, 0, fin, 1, TCP_ST_EST);
    CHECK(fp_stop_writes == 1 && cmd_count(7, TCP_CMD_FP_RESUME) == 1 && be32at(FR_TCP_FP_SND) == 5555u
          && be32at(FR_TCP_FP_RCV) == 7777u && R[FR_FP_ENABLE] == 0, "stopped; SND_MAX / RCV_NXT handed back, RESUME");
    CHECK(txb(6) == IPERF3_EXCHANGE_RESULTS, "EXCHANGE_RESULTS");
    rx_json(6, CLI_RES, -1);
    CHECK(tx_json(6, js, sizeof js) > 0 && strstr(js, "\"bytes\":4730000000,") && json_ok(js), "results carry the final total: %s", js);
    CHECK(txb(6) == IPERF3_DISPLAY_RESULTS, "DISPLAY_RESULTS");
    pollx(6, TCP_F_FIN, DONE_B, 1, TCP_ST_CLOSE_WAIT);
    CHECK(!jobs_busy() && str_is(cur(), "state", "done") && num(J, "retx") == 9, "done: %s", J);
    CHECK(cmd_count(7, TCP_CMD_CLOSE) == 1 && cmd_count(7, TCP_CMD_ABORT) == 0, "data connection closed (not reset)");
    CHECK(cmd_count(6, TCP_CMD_CLOSE) >= 1 && cmd_count(6, TCP_CMD_ACKEV) >= 1, "control closed, events acknowledged");
    CHECK(R[FR_TCP_LISTEN] == 0x03 && mbx_b == 0, "data_expect off, mailbox port released");
    CHECK(count_det() == 6, "final checkpoint with the last partial second (%d)", count_det());

    seq = newest_seq();
    r = rec(seq);
    CHECK(json_ok(r) && strlen(r) <= 1176, "record valid, fits the body area");
    CHECK(str_is(r, "kind", "iperf3-server") && str_is(r, "result", "done") && num(r, "reason") == 0
          && num(r, "local_port") == 5201 && num(r, "peer_port") == 50000 && num(r, "proto") == 6
          && num(r, "board_sends") == 0 && str_is(r, "local", "192.168.1.50") && str_is(r, "peer_version", "3.16"),
          "record identity: %s", r);
    CHECK(num(r, "bytes") == 4730000000LL && num(r, "nsamples") == 41 && num(r, "time_s") == 40 && num(r, "len") == 100000
          && num(r, "retx") == 9, "record results: %s", r);
    /* G2 */
    CHECK(num(r, "start_mono_us") == 10000000LL && num(r, "start_utc_us") - num(r, "start_mono_us") == UTC0,
          "G2: start_utc and start_mono are both the data start (utc-mono %lld, want %lld)",
          num(r, "start_utc_us") - num(r, "start_mono_us"), UTC0);
    CHECK(num(r, "end_mono_us") == 50500000LL && num(r, "end_utc_us") - num(r, "end_mono_us") == UTC0, "end times");

    jw_init(&w, J, 1177);
    CHECK(jobs_render_journal_ivl(&w, seq, 0) == 0, "ivl page 1");
    CHECK(count_sub(J, ",117000000]") == 40 && strstr(J, "[37,117000000]") && num(J, "next") == 40 && num(J, "n") == 41
          && strstr(J, "\"complete\":true") && json_ok(J), "40 samples of 117000000 across the 2^32 wrap: %s", J);
    jw_init(&w, J, 1177);
    CHECK(jobs_render_journal_ivl(&w, seq, 40) == 0 && strstr(J, "\"s\":[[41,50000000]]") && num(J, "next") == -888888888LL
          && strstr(J, "\"complete\":true"), "page 2: the last 0.5 s as sample 41: %s", J);
    CHECK(model_err == 0, "model errors %d", model_err);
}

static void g3_client_tcp(void)
{
    static char js[1600];
    uint8_t cookie[IPERF3_COOKIE_SIZE]; uint16_t L; int k; const char *r;
    iperf3_params_t p = prm(0, 10, 0);
    fresh();
    NOW = 2000;
    CHECK(jobs_start_iperf_client(PIP, 5201, &p, 99) == 0, "client start");
    CHECK(ncn == 1 && CN[0].slot == 6 && CN[0].ip == PIP && CN[0].port == 5201 && CN[0].lport >= 49152u, "control connect");
    L = CN[0].lport;
    CHECK(str_is(cur(), "kind", "iperf3-client") && str_is(J, "dir", "board->peer") && num(J, "init") == 99
          && num(J, "time_s") == 10 && str_is(J, "state", "starting"), "client job: %s", J);
    SEL[6].pp = 5201; SEL[6].lp = L;
    pollx(6, TCP_F_CONN, NULL, 0, TCP_ST_EST);
    CHECK(SL[6].tn == IPERF3_COOKIE_SIZE, "cookie on connect");
    memcpy(cookie, SL[6].tx, sizeof cookie); SL[6].tr = IPERF3_COOKIE_SIZE;
    rx1(6, IPERF3_PARAM_EXCHANGE);
    CHECK(tx_json(6, js, sizeof js) > 0 && strstr(js, "\"tcp\":true") && strstr(js, "\"time\":10,"), "parameters: %s", js);
    rx1(6, IPERF3_CREATE_STREAMS);
    CHECK(ncn == 2 && CN[1].slot == 7 && CN[1].ip == PIP && CN[1].port == 5201 && CN[1].lport == (uint16_t)(L ^ 1u),
          "data connection from the neighbouring port (%u vs %u)", (unsigned)CN[1].lport, (unsigned)L);
    SEL[7].pp = 5201; SEL[7].lp = (uint16_t)(L ^ 1u);
    pollx(7, TCP_F_CONN, NULL, 0, TCP_ST_EST);
    CHECK(SL[7].tn == IPERF3_COOKIE_SIZE && memcmp(SL[7].tx, cookie, sizeof cookie) == 0, "same cookie on the data connection");
    NOW = 2500;
    rx1(6, IPERF3_TEST_START);
    CHECK(R[FR_FP_MODE] == IPERF3_FP_TCP_SOURCE && cmd_count(7, TCP_CMD_FP_HANDOFF) == 1
          && be32at(FR_FP_PORTS) == (((uint32_t)(L ^ 1u) << 16) | 5201u) && be32at(FR_FP_MAX_MS) == 20000u, "TCP source armed");
    rx1(6, IPERF3_TEST_RUNNING);
    CHECK(str_is(cur(), "state", "running"), "running");
    for (k = 1; k <= 9; k++) { setbe(FR_FP_TX_PAY, (uint64_t)k * 100000000u, 8); NOW = 2500u + 1000u * (uint32_t)k; idle_poll(); }
    CHECK(num(cur(), "ivl_n") == 9 && SL[6].tr == SL[6].tn, "9 samples, nothing sent yet");
    setbe(FR_FP_TX_PAY, 1000000000ull, 8); NOW = 12500; idle_poll();
    CHECK(txb(6) == IPERF3_TEST_END && fp_stop_writes == 1, "TEST_END at -t");
    CHECK(num(cur(), "ivl_n") == 10 && num(J, "ivl_b") == 100000000, "G3: the 10th second is sampled at the stop: %s", J);
    rx1(6, IPERF3_EXCHANGE_RESULTS);
    CHECK(tx_json(6, js, sizeof js) > 0 && strstr(js, "\"bytes\":1000000000,") && strstr(js, "\"sender_has_retransmits\":1"),
          "client results: %s", js);
    rx_json(6, SRV_RES, IPERF3_DISPLAY_RESULTS);
    CHECK(txb(6) == IPERF3_IPERF_DONE && !jobs_busy() && str_is(cur(), "state", "done"), "client done");
    CHECK(cmd_count(7, TCP_CMD_CLOSE) == 1 && cmd_count(7, TCP_CMD_ABORT) == 0, "data connection closed");
    r = rec(newest_seq());
    CHECK(str_is(r, "kind", "iperf3-client") && num(r, "local_port") == L && num(r, "peer_port") == 5201
          && num(r, "board_sends") == 1 && num(r, "bytes") == 1000000000LL && num(r, "nsamples") == 10
          && num(r, "initiator") == 99, "client record (local port of the control connection): %s", r);
    CHECK(num(r, "start_utc_us") - num(r, "start_mono_us") == UTC0 && num(r, "start_mono_us") == 9500000LL, "start = arm");
    CHECK(model_err == 0, "model errors %d", model_err);
}

static void g4_ping(void)
{
    const char *r; uint32_t id;
    fresh(); NOW = 5000;
    CHECK(jobs_start_ping(PIP, 4, 56, 1000, 1000, 77) == 0, "ping start");
    id = (uint32_t)num(cur(), "id");
    CHECK(be32at(FR_PING_TARGET) == PIP && be32at(FR_PING_ID_SIZE) == (((id & 0xFFFFu) << 16) | 56u)
          && be32at(FR_PING_CNT_INT) == ((4u << 16) | 1000u) && be32at(FR_PING_TIMEOUT) == 1000000u && ping_go == 1,
          "ping engine registers");
    CHECK(str_is(J, "kind", "ping") && str_is(J, "state", "running") && num(J, "rtt_min_us") == -888888888LL
          && count_det() == 1, "running, no RTT yet, start checkpoint: %s", J);
    pq[0] = 1500; pq[1] = 2500; pq[2] = 500; pqn = 3; ping_sync();
    setbe(FR_PING_SENT, (4u << 16) | 3u, 4); R[FR_PING_BUSY] = 0;
    NOW = 10000; idle_poll();
    CHECK(str_is(cur(), "state", "done") && num(J, "sent") == 4 && num(J, "recv") == 3 && num(J, "rtt_min_us") == 500
          && num(J, "rtt_max_us") == 2500 && json_ok(J), "ping done: %s", J);
    r = rec(newest_seq());
    CHECK(str_is(r, "kind", "ping") && num(r, "ping_sent") == 4 && num(r, "ping_recv") == 3 && num(r, "lost") == 1
          && num(r, "packets") == 4 && strstr(r, "\"rtt_us\":[500,1500,2500]") && num(r, "proto") == 1
          && num(r, "board_sends") == 1 && num(r, "initiator") == 77 && num(r, "local_port") == 0 && num(r, "len") == 56,
          "ping record (local port 0, was 5201): %s", r);

    /* the last reply lands between the FIFO drain and the BUSY read */
    fresh(); NOW = 5000;
    CHECK(jobs_start_ping(PIP, 4, 56, 1000, 1000, 77) == 0, "ping start");
    pq[0] = 1500; pq[1] = 2500; pq[2] = 500; pqn = 3; ping_sync();
    setbe(FR_PING_SENT, (4u << 16) | 3u, 4);
    race = 1; race_rtt = 700;
    idle_poll();
    CHECK(jobs_busy(), "BUSY was read first: not finished in the poll where the engine finished");
    idle_poll();
    r = rec(newest_seq());
    CHECK(!jobs_busy() && num(r, "ping_recv") == 4 && num(r, "lost") == 0 && strstr(r, "\"rtt_us\":[500,1300,2500]"),
          "G4: the last reply is counted (was 3 received, 1 lost): %s", r);

    /* engine never finishes */
    fresh(); NOW = 5000;
    CHECK(jobs_start_ping(PIP, 4, 56, 1000, 1000, 77) == 0, "ping start");
    setbe(FR_PING_SENT, (4u << 16) | 0u, 4);
    NOW = 12000; idle_poll();
    CHECK(jobs_busy() && ping_stop == 0, "no watchdog at count*interval + timeout + 2 s");
    NOW = 12001; idle_poll();
    CHECK(!jobs_busy() && str_is(cur(), "state", "failed") && num(J, "reason") == 1 && ping_stop == 1,
          "watchdog: STOP, FAILED timeout: %s", J);

    /* limits, busy, cancel */
    fresh();
    CHECK(jobs_start_ping(PIP, 0, 56, 1000, 1000, 1) == -2 && jobs_start_ping(PIP, 1001, 56, 1000, 1000, 1) == -2
          && jobs_start_ping(PIP, 4, 1025, 1000, 1000, 1) == -2 && jobs_start_ping(PIP, 4, 56, 9, 1000, 1) == -2
          && jobs_start_ping(PIP, 4, 56, 1000, 0, 1) == -2 && jobs_start_ping(PIP, 4, 56, 1000, 5001, 1) == -2
          && ping_go == 0 && !jobs_busy(), "ping limits");
    CHECK(jobs_start_ping(PIP, 1000, 1024, 10, 5000, 1) == 0 && jobs_start_ping(PIP, 4, 56, 1000, 1000, 1) == -1,
          "edges accepted; busy -> -1");
    jobs_stop();
    CHECK(!jobs_busy() && str_is(cur(), "state", "cancelled") && num(J, "reason") == -1 && ping_stop == 1, "cancel: %s", J);

    /* checkpoints by time */
    fresh(); NOW = 1000;
    CHECK(jobs_start_ping(PIP, 20, 56, 1000, 1000, 1) == 0 && count_det() == 1, "ping start, start checkpoint");
    NOW = 10999; idle_poll();
    CHECK(count_det() == 1, "no checkpoint before 10 s");
    NOW = 11000; idle_poll();
    CHECK(count_det() == 2, "checkpoint at 10 s");
    NOW = 21000; idle_poll();
    CHECK(count_det() == 3, "and at 20 s");
    jobs_stop();
    CHECK(model_err == 0, "model errors %d", model_err);
}

static void g5_refusal(void)
{
    uint32_t id;
    fresh();
    CHECK(jobs_start_ping(PIP, 20, 56, 1000, 1000, 1) == 0, "ping start");
    id = (uint32_t)num(cur(), "id");
    SEL[6].ip = OTHER;
    pollx(6, TCP_F_CONN, NULL, 0, TCP_ST_EST);
    CHECK(SL[6].tn == 1 && SL[6].tx[0] == 0xFF && cmd_count(6, TCP_CMD_CLOSE) == 1, "during a ping: ACCESS_DENIED + close");
    CHECK((uint32_t)num(cur(), "id") == id && str_is(J, "kind", "ping") && str_is(J, "state", "running"), "ping kept: %s", J);
    jobs_stop();

    fresh();
    srv_running(P_TCP40);
    id = (uint32_t)num(cur(), "id");
    SEL[6].ip = OTHER;
    pollx(6, TCP_F_CONN, NULL, 0, TCP_ST_EST);
    CHECK(txb(6) == 0xFF, "during an iperf3 test: ACCESS_DENIED");
    CHECK((uint32_t)num(cur(), "id") == id && str_is(J, "kind", "iperf3-server") && str_is(J, "state", "running")
          && str_is(J, "peer", "192.168.1.100"), "G5: the running test is kept (was replaced by a new job): %s", J);
    jobs_stop();
}

static void g6_data_slot(void)
{
    static uint8_t bad[IPERF3_COOKIE_SIZE];
    fresh();
    srv_running(P_TCP40);
    jobs_stop();
    CHECK(txb(6) == IPERF3_SERVER_TERMINATE && str_is(cur(), "state", "cancelled") && num(J, "reason") == 10,
          "cancel: SERVER_TERMINATE, cancelled (10): %s", J);
    CHECK(cmd_first(7, TCP_CMD_FP_RESUME) >= 0 && cmd_first(7, TCP_CMD_ABORT) > cmd_first(7, TCP_CMD_FP_RESUME),
          "G6: data connection handed back, then reset (it was left open)");
    CHECK(R[FR_TCP_LISTEN] == 0x03 && mbx_b == 0, "released");

    fresh();
    srv_running(P_TCP40);
    pollx(7, TCP_F_RST, NULL, 0, TCP_ST_CLOSED);
    jobs_stop();
    CHECK(cmd_count(7, TCP_CMD_ABORT) == 0, "peer already reset the data connection: no ABORT");

    fresh();
    pollx(7, TCP_F_CONN, NULL, 0, TCP_ST_EST);
    CHECK(cmd_count(7, TCP_CMD_ABORT) == 1 && !jobs_busy(), "stray data connection reset");

    fresh();
    pollx(6, TCP_F_CONN, NULL, 0, TCP_ST_EST);
    pollx(6, 0, CK, sizeof CK, TCP_ST_EST);
    rx_json(6, P_TCP40, -1);
    SL[6].tr = SL[6].tn;
    memcpy(bad, CK, sizeof bad); bad[5] ^= 1;
    pollx(7, TCP_F_CONN, bad, sizeof bad, TCP_ST_EST);
    CHECK(txb(6) == 0xFE && str_is(cur(), "state", "failed") && num(J, "reason") == 4, "cookie mismatch: SERVER_ERROR, failed (4): %s", J);
    CHECK(cmd_count(7, TCP_CMD_ABORT) == 1 && cmd_count(7, TCP_CMD_FP_HANDOFF) == 0, "the data connection with the wrong cookie is reset");
}

static void g7_server_udp(void)
{
    static char js[1600];
    const char *r;
    fresh(); NOW = 1000;
    pollx(6, TCP_F_CONN, NULL, 0, TCP_ST_EST);
    pollx(6, 0, CK, sizeof CK, TCP_ST_EST);
    CHECK(txb(6) == IPERF3_PARAM_EXCHANGE, "PARAM_EXCHANGE");
    rx_json(6, P_UDP, -1);
    CHECK(txb(6) == IPERF3_CREATE_STREAMS && mbx_b == 5201, "CREATE_STREAMS, mailbox on 5201");
    CHECK(jobs_on_udp(PIP, 40000, 6000, (const uint8_t *)"9876", 4) == 0, "datagram for another port not taken");
    NOW = 1500;
    CHECK(jobs_on_udp(PIP, 40000, 5201, (const uint8_t *)"9876", 4) == 1, "connect datagram taken");
    CHECK(nmt == 1 && MT[0].ip == PIP && MT[0].pp == 40000 && MT[0].lp == 5201 && MT[0].n == 4 && memcmp(MT[0].b, "6789", 4) == 0,
          "reply \"6789\" through the mailbox");
    CHECK(R[FR_FP_MODE] == IPERF3_FP_UDP_SINK && R[FR_FP_MODE + 1] == 2 && R[FR_FP_MODE + 2] == 0,
          "FP_MODE {UDP sink, PCOUNT64, 0}: %02X %02X", R[FR_FP_MODE], R[FR_FP_MODE + 1]);
    CHECK(be32at(FR_FP_PORTS) == ((5201u << 16) | 40000u) && be32at(FR_FP_UDP_LEN) == (1448u << 16)
          && be32at(FR_FP_RATE) == 68u && be32at(FR_FP_MAX_MS) == 15000u, "UDP ports, length, rate Q16 = 68, max time");
    CHECK(cmd_count(7, TCP_CMD_FP_HANDOFF) == 0 && R[FR_FP_ENABLE] == 1, "no TCP handoff for UDP");
    CHECK(txb(6) == IPERF3_TEST_START && txb(6) == IPERF3_TEST_RUNNING, "running");
    NOW = 6500;
    setbe(FR_FP_RX_PAY, 1448000u, 8);
    setbe(FR_FP_STATS + 32, 1000u, 4); setbe(FR_FP_STATS + 36, 5u, 4); setbe(FR_FP_STATS + 40, 2u, 4);
    setbe(FR_FP_STATS + 44, 80904192u, 4);                    /* 1234.5 us */
    rx1(6, IPERF3_TEST_END);
    CHECK(txb(6) == IPERF3_EXCHANGE_RESULTS, "EXCHANGE_RESULTS");
    rx_json(6, CLI_RES, -1);
    CHECK(tx_json(6, js, sizeof js) > 0 && strstr(js, "\"errors\":5,") && strstr(js, "\"packets\":1005,")
          && strstr(js, "\"jitter\":0.001234500") && strstr(js, "\"bytes\":1448000,"), "UDP results from the FP registers: %s", js);
    CHECK(txb(6) == IPERF3_DISPLAY_RESULTS, "DISPLAY_RESULTS");
    pollx(6, 0, DONE_B, 1, TCP_ST_EST);
    r = rec(newest_seq());
    CHECK(str_is(r, "result", "done") && num(r, "proto") == 17 && num(r, "lost") == 5 && num(r, "packets") == 1000
          && num(r, "ooo") == 2 && num(r, "jit_q16") == 80904192LL && num(r, "bytes") == 1448000 && num(r, "len") == 1448
          && num(r, "bitrate") == 1048576 && num(r, "nsamples") == 1, "UDP record: %s", r);
    CHECK(mbx_b == 0 && cmds_on(7) == 0 && R[FR_TCP_LISTEN] == 0x03, "ports released, slot 7 never touched");
}

static void g8_client_start(void)
{
    iperf3_params_t p;
    uint32_t id1;
    fresh();
    id1 = ping_done(800);
    p = prm(0, 0, 0);    CHECK(jobs_start_iperf_client(PIP, 5201, &p, 1) == -2, "-t 0");
    p = prm(0, 601, 0);  CHECK(jobs_start_iperf_client(PIP, 5201, &p, 1) == -2, "-t 601");
    p = prm(1, 5, 15);   CHECK(jobs_start_iperf_client(PIP, 5201, &p, 1) == -2, "UDP -l 15");
    p = prm(0, 10, 0);   CHECK(jobs_start_iperf_client(0, 5201, &p, 1) == -2 && jobs_start_iperf_client(PIP, 0, &p, 1) == -2, "no peer / port");
    CHECK(ncn == 0 && (uint32_t)num(cur(), "id") == id1 && str_is(J, "kind", "ping") && str_is(J, "state", "done"),
          "G8: refused parameters leave the last job shown (was none/starting): %s", J);
    connect_fail = 1;
    CHECK(jobs_start_iperf_client(PIP, 5201, &p, 1) == 0, "start with a refused connect");
    CHECK(!jobs_busy() && (uint32_t)num(cur(), "id") == id1 + 1 && str_is(J, "kind", "iperf3-client")
          && str_is(J, "state", "failed") && num(J, "reason") == 2, "no job id used by the refusals; connect failure = failed (2): %s", J);
    CHECK(str_is(rec(newest_seq()), "result", "failed") && num(J, "time_s") == 10, "and journalled: %s", J);
    connect_fail = 0;
    CHECK(jobs_start_ping(PIP, 20, 56, 1000, 1000, 1) == 0 && jobs_start_iperf_client(PIP, 5201, &p, 1) == -1, "busy -> -1");
    jobs_stop();

    fresh();
    p = prm(1, 5, 1448);
    CHECK(jobs_start_iperf_client(PIP, 5201, &p, 1) == 0, "UDP client start");
    CHECK(mbx_a == MBX_NTP_PORT && mbx_b == CN[0].lport && mbx_b >= 49152u, "mailbox on the client's own port");
    jobs_stop();
    CHECK(SL[6].tn == 0 && str_is(cur(), "state", "cancelled") && num(J, "reason") == 10 && mbx_b == 0,
          "cancel before the connection: nothing sent, cancelled, mailbox released: %s", J);
}

static void g9_journal_pages(void)
{
    uint32_t a, ids[8], c; int n; jw_t w;
    fresh();
    a = ping_done(100); (void)ping_done(200); (void)ping_done(300);
    jw_init(&w, J, 1177); c = jobs_render_journal(&w, 0, 2);
    n = row_ids(J, ids, 8);
    CHECK(json_ok(J) && n == 2 && ids[0] == a + 2 && ids[1] == a + 1, "page 1: newest first: %s", J);
    jw_init(&w, J, 1177); c = jobs_render_journal(&w, c, 2);
    n = row_ids(J, ids, 8);
    CHECK(json_ok(J) && n == 1 && ids[0] == a, "page 2: the oldest, BOOT record skipped: %s", J);
    jw_init(&w, J, 1177); (void)jobs_render_journal(&w, c, 2);
    CHECK(strcmp(J, "[]") == 0, "page 3 empty: %s", J);
    jw_init(&w, J, 1177); jobs_render_journal_info(&w);
    CHECK(json_ok(J) && num(J, "next_seq") > 0, "info: %s", J);
}

int main(void)
{
    g1_g2_server_tcp(); g3_client_tcp(); g4_ping(); g5_refusal(); g6_data_slot(); g7_server_udp();
    g8_client_start(); g9_journal_pages();
    printf("test_jobs: %d checks, %d failures -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
