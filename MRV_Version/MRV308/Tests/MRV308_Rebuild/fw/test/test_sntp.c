/* MRV308_Rebuild - host unit tests for fw/sntp.c (test plan T-6, TIME-01..04).
 * STATUS: written offline 2026-12-03, not compiled, not run. Plain C99, no framework:
 *   gcc -std=c99 -Wall -Wextra -O1 -I.. test_sntp.c ../sntp.c -o test_sntp && ./test_sntp
 * (fw/test/run_tests.ps1 does this with gcc, clang or MSVC). Exit code 0 = all pass.
 *
 *  T1  conversions: fixed points 1970, 2026, NTP era rollover 2036-02-07 06:28:15/16,
 *      Unix 32-bit rollover 2038-01-19 03:14:07/08, era limits 1968 and 2104; exact
 *      microsecond round trip in both eras
 *  T2  request format, first poll 1 s after init, nonce odd and in the transmit field
 *  T3  timeout backoff 4, 8, 16, 32, 64, 64 s; no server -> no requests
 *  T4  good exchange: offset exact with symmetric paths, delay, uncertainty, stratum,
 *      next poll after 64 s, first sync reports no step
 *  T5  step: the server moves 10 min ahead -> last_step = +600 s, monotonic time untouched
 *  T6  rejections that keep waiting (short, source IP/port, mode, version, origin): counted,
 *      clock unchanged, the genuine answer that follows is still accepted
 *  T7  rejections that end the wait (stratum 16, unknown KoD, LI=3, zero rec/xmt, T3<T2,
 *      negative delay, delay > 1 s): counted, clock unchanged, next poll scheduled
 *  T8  unsolicited reply -> origin, counted
 *  T9  KoD RATE doubles the interval and a later timeout does not shorten it
 *  T10 KoD DENY: no more requests; earlier sync free-runs as holdover, invalid without one
 *  T11 aging: synced <= 3 polls, holdover <= 24 h, then stale; uncertainty + 100 ppm
 *  T12 exchanges straddling the 2036 era rollover and the 2038 Unix rollover */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "sntp.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define SRV    0xC0A8010Au
#define US     1000000LL
#define ROLL36 2085978496LL                 /* 2036-02-07 06:28:16 UTC, NTP seconds wrap to 0 */
#define ROLL38 2147483648LL                 /* 2038-01-19 03:14:08 UTC, Unix seconds pass 2^31 */

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)(v >> 32)); put32(p + 4, (uint32_t)v); }
static uint64_t get64(const uint8_t *p) { uint64_t v = 0; int i; for (i = 0; i < 8; i++) v = (v << 8) | p[i]; return v; }

typedef struct {
    int li, vn, mode, stratum; const char *refid;
    uint32_t root_delay_q16, root_disp_q16;
    uint64_t org, rec, xmt;
} reply_t;

static void build(uint8_t p[48], const reply_t *r)
{
    memset(p, 0, 48);
    p[0] = (uint8_t)((r->li << 6) | (r->vn << 3) | r->mode); p[1] = (uint8_t)r->stratum; p[2] = 6; p[3] = (uint8_t)-20;
    put32(&p[4], r->root_delay_q16); put32(&p[8], r->root_disp_q16);
    memcpy(&p[12], r->refid ? r->refid : "GPS\0", 4);
    put64(&p[24], r->org); put64(&p[32], r->rec); put64(&p[40], r->xmt);
}

/* --------------------------------------------------------------------- a modelled server
 * Its UTC at monotonic time m is m + B. One-way path delay DLY, processing PROC: for a
 * request sent at t1, T2 = t1 + DLY + B, T3 = T2 + PROC, t4 = t1 + 2*DLY + PROC. */
static int64_t B = 1796300000LL * US;          /* 2026-12-03 */
#define DLY  900
#define PROC 100

static uint64_t nonce;
static uint64_t now_us = 10 * US;

static int request(sntp_t *s)                  /* advance to the next poll and send */
{
    uint8_t pkt[48];
    int k;
    if (now_us < s->next_mono_us) now_us = s->next_mono_us;
    k = sntp_poll(s, now_us, 0x123456789ABCDEF0ull ^ now_us, pkt);
    if (k) nonce = get64(&pkt[40]);
    return k;
}

/* genuine answer to the request in flight; returns the error and advances now_us to t4 */
static sntp_err_t answer(sntp_t *s, reply_t *r, int64_t proc, int64_t dly_back)
{
    uint8_t p[48];
    uint64_t t1 = s->t1_mono_us;
    int64_t t2 = (int64_t)t1 + DLY + B, t3 = t2 + proc;
    reply_t g = { 0, 4, 4, 2, "GPS", 0x00000083u /* 2 ms */, 0x00000041u /* 1 ms */, 0, 0, 0 };
    if (!r) r = &g;
    if (!r->org) r->org = nonce;
    if (!r->rec) r->rec = unix_us_to_ntp64(t2);
    if (!r->xmt) r->xmt = unix_us_to_ntp64(t3);
    build(p, r);
    now_us = t1 + DLY + (uint64_t)proc + (uint64_t)dly_back;
    return sntp_receive(s, p, 48, SRV, 123, now_us);
}
static sntp_err_t good(sntp_t *s) { return answer(s, NULL, PROC, DLY); }

static void synced(sntp_t *s)                  /* fresh client, synced once */
{
    now_us = 10 * US;
    sntp_init(s, SRV, now_us);
    request(s);
    good(s);
}

/* ===================================================================== tests */
static void t1_conversions(void)
{
    static const struct { int64_t unix_s; uint32_t ntp_s; const char *what; } pts[] = {
        { 0,             2208988800u, "1970-01-01" },
        { 1796300000LL,  4005288800u, "2026-12-03" },
        { ROLL36 - 1,    0xFFFFFFFFu, "2036-02-07 06:28:15 (last of era 0)" },
        { ROLL36,        0x00000000u, "2036-02-07 06:28:16 (first of era 1)" },
        { ROLL38 - 1,    61505151u,   "2038-01-19 03:14:07" },
        { ROLL38,        61505152u,   "2038-01-19 03:14:08 (past Unix 2^31)" },
        { -61505152LL,   0x80000000u, "1968-01-20 03:14:08 (era 0 lower limit)" },
        { 4233462143LL,  0x7FFFFFFFu, "2104-02-26 09:42:23 (era 1 upper limit)" },
    };
    static const int64_t fr[] = { 0, 1, 2, 3, 499999, 500000, 500001, 999998, 999999 };
    unsigned i, j;
    for (i = 0; i < sizeof pts / sizeof pts[0]; i++) {
        uint64_t n = unix_us_to_ntp64(pts[i].unix_s * US);
        CHECK((uint32_t)(n >> 32) == pts[i].ntp_s && (uint32_t)n == 0, "T1 unix->ntp %s: got %08x.%08x", pts[i].what, (unsigned)(n >> 32), (unsigned)n);
        CHECK(ntp64_to_unix_us((uint64_t)pts[i].ntp_s << 32) == pts[i].unix_s * US, "T1 ntp->unix %s", pts[i].what);
        for (j = 0; j < sizeof fr / sizeof fr[0]; j++) {
            int64_t u = pts[i].unix_s * US + fr[j];
            CHECK(ntp64_to_unix_us(unix_us_to_ntp64(u)) == u, "T1 round trip %s +%lld us", pts[i].what, (long long)fr[j]);
        }
    }
    CHECK(ntp64_to_unix_us(((uint64_t)4005288800u << 32) | 0x80000000u) == 1796300000LL * US + 500000, "T1 half-second fraction");
}

static void t2_request_format(void)
{
    sntp_t s; uint8_t p[48]; int i, other = 0;
    sntp_init(&s, SRV, 0);
    CHECK(sntp_poll(&s, 999999, 42, p) == 0, "T2 no request before 1 s");
    CHECK(sntp_poll(&s, 1000000, 42, p) == 1, "T2 request at 1 s");
    CHECK(p[0] == 0x23, "T2 LI 0, VN 4, mode 3 (got %02x)", p[0]);
    for (i = 1; i < 40; i++) other |= p[i];
    CHECK(other == 0, "T2 all fields before the transmit timestamp are zero");
    CHECK(get64(&p[40]) == (42u | 1u) && (get64(&p[40]) & 1), "T2 transmit timestamp = odd nonce");
    CHECK(sntp_poll(&s, 1500000, 43, p) == 0, "T2 no second request while one is in flight");
}

static void t3_backoff(void)
{
    sntp_t s; uint8_t p[48];
    static const unsigned expect[] = { 4, 8, 16, 32, 64, 64, 64 };
    uint64_t t = 1 * US; unsigned i;
    sntp_init(&s, SRV, 0);
    CHECK(sntp_poll(&s, t, 7, p) == 1, "T3 first request");
    for (i = 0; i < sizeof expect / sizeof expect[0]; i++) {
        t += (uint64_t)SNTP_TIMEOUT_MS * 1000u;
        CHECK(sntp_poll(&s, t, 7, p) == 0 && s.timeouts == i + 1, "T3 timeout %u detected", i + 1);
        CHECK(s.next_mono_us == t + (uint64_t)expect[i] * US, "T3 retry %u after %u s (got %llu us)", i + 1, expect[i], (unsigned long long)(s.next_mono_us - t));
        CHECK(sntp_poll(&s, s.next_mono_us - 1, 7, p) == 0, "T3 not early");
        t = s.next_mono_us;
        CHECK(sntp_poll(&s, t, 7, p) == 1, "T3 retry %u sent", i + 1);
    }
    sntp_init(&s, 0, 0);
    CHECK(sntp_poll(&s, 100 * US, 7, p) == 0, "T3 no server configured -> no request");
}

static void t4_good(void)
{
    sntp_t s; int64_t utc; uint32_t unc; sntp_state_t st;
    now_us = 10 * US; sntp_init(&s, SRV, now_us);
    CHECK(sntp_status(&s, now_us, &utc, &unc) == SNTP_UNSYNCED && utc == 0, "T4 unsynced before the first answer");
    CHECK(request(&s) == 1, "T4 request");
    CHECK(good(&s) == SNTP_OK, "T4 genuine answer accepted");
    st = sntp_status(&s, now_us, &utc, &unc);
    CHECK(st == SNTP_SYNCED, "T4 synced");
    CHECK(utc == (int64_t)now_us + B, "T4 offset exact with symmetric paths (err %lld us)", (long long)(utc - ((int64_t)now_us + B)));
    CHECK(s.last_delay_us == 2 * DLY, "T4 delay = round trip minus server time (%u)", s.last_delay_us);
    /* d/2 + root delay/2 + root dispersion: 900 + 1000 + 991 (0x41/65536 s, truncated) */
    CHECK(unc == DLY + (uint32_t)((0x83ull * 1000000u >> 16) / 2) + (uint32_t)(0x41ull * 1000000u >> 16), "T4 uncertainty %u", unc);
    CHECK(s.stratum == 2 && s.good == 1 && s.bad == 0 && s.last_step_us == 0, "T4 stratum, counters, no step on first sync");
    CHECK(s.next_mono_us == now_us + (uint64_t)SNTP_POLL_S * US && !s.in_flight, "T4 next poll after 64 s");
}

static void t5_step(void)
{
    sntp_t s; int64_t utc; uint32_t unc; uint64_t mono_before;
    synced(&s);
    B += 600 * US;                                       /* server moves 10 min ahead */
    request(&s); mono_before = now_us;
    CHECK(good(&s) == SNTP_OK, "T5 answer after the step accepted");
    CHECK(s.last_step_us == 600 * US, "T5 step +600 s reported (%lld)", (long long)s.last_step_us);
    CHECK(sntp_status(&s, now_us, &utc, &unc) == SNTP_SYNCED && utc == (int64_t)now_us + B, "T5 new time applied");
    CHECK(now_us > mono_before, "T5 monotonic time only moves forward (the step is in base, not in mono)");
    B -= 600 * US;
}

static void t6_keep_waiting(void)
{
    sntp_t s; uint8_t p[48]; int64_t base0; uint32_t bad0;
    reply_t r;
    synced(&s); base0 = s.base_us;
    request(&s);
    bad0 = s.bad;
    /* each of these is answered to the request in flight; it must be counted and ignored */
    memset(&r, 0, sizeof r); r.vn = 4; r.mode = 4; r.stratum = 2; r.org = nonce;
    r.rec = unix_us_to_ntp64((int64_t)s.t1_mono_us + B + 3600 * US); r.xmt = r.rec;         /* 1 h off */
    build(p, &r);
    CHECK(sntp_receive(&s, p, 47, SRV, 123, now_us + 2000) == SNTP_E_SHORT, "T6 short");
    CHECK(sntp_receive(&s, p, 48, SRV + 1, 123, now_us + 2000) == SNTP_E_SOURCE, "T6 foreign source IP");
    CHECK(sntp_receive(&s, p, 48, SRV, 124, now_us + 2000) == SNTP_E_SOURCE, "T6 source port not 123");
    r.mode = 3; build(p, &r); CHECK(sntp_receive(&s, p, 48, SRV, 123, now_us + 2000) == SNTP_E_MODE, "T6 mode 3"); r.mode = 4;
    r.vn = 2; build(p, &r); CHECK(sntp_receive(&s, p, 48, SRV, 123, now_us + 2000) == SNTP_E_VERSION, "T6 version 2");
    r.vn = 5; build(p, &r); CHECK(sntp_receive(&s, p, 48, SRV, 123, now_us + 2000) == SNTP_E_VERSION, "T6 version 5"); r.vn = 4;
    r.org = nonce ^ 0x10; build(p, &r); CHECK(sntp_receive(&s, p, 48, SRV, 123, now_us + 2000) == SNTP_E_ORIGIN, "T6 origin mismatch");
    CHECK(s.bad == bad0 + 7 && s.last_err == SNTP_E_ORIGIN, "T6 all seven counted (bad %u)", s.bad - bad0);
    CHECK(s.in_flight && s.base_us == base0 && s.good == 1, "T6 still waiting, clock not stepped");
    CHECK(good(&s) == SNTP_OK && s.good == 2, "T6 the genuine answer that follows is accepted");
    /* version 3 servers are valid */
    request(&s);
    { reply_t v3 = { 0, 3, 4, 2, "GPS", 0, 0, 0, 0, 0 }; CHECK(answer(&s, &v3, PROC, DLY) == SNTP_OK, "T6 NTPv3 answer accepted"); }
}

static void t7_end_wait(void)
{
    static const struct { const char *what; int stratum; const char *refid; int li; int zero; int order; sntp_err_t e; } c[] = {
        { "stratum 16",              16, "GPS",  0, 0, 0, SNTP_E_STRATUM },
        { "KoD unknown code",         0, "XXXX", 0, 0, 0, SNTP_E_STRATUM },
        { "LI=3 (unsynchronised)",    2, "GPS",  3, 0, 0, SNTP_E_LEAP_ALARM },
        { "transmit timestamp zero",  2, "GPS",  0, 1, 0, SNTP_E_ZERO_TX },
        { "receive timestamp zero",   2, "GPS",  0, 2, 0, SNTP_E_ZERO_TX },
        { "T3 before T2",             2, "GPS",  0, 0, 1, SNTP_E_DELAY },
        { "negative delay",           2, "GPS",  0, 0, 2, SNTP_E_DELAY },
        { "delay over 1 s",           2, "GPS",  0, 0, 3, SNTP_E_DELAY },
    };
    unsigned i;
    for (i = 0; i < sizeof c / sizeof c[0]; i++) {
        sntp_t s; int64_t base0; uint32_t bad0; sntp_err_t e; reply_t r;
        synced(&s); base0 = s.base_us; bad0 = s.bad;
        request(&s);
        memset(&r, 0, sizeof r); r.vn = 4; r.mode = 4; r.stratum = c[i].stratum; r.refid = c[i].refid; r.li = c[i].li;
        if (c[i].order == 1) {                                 /* T3 = T2 - 1 ms */
            r.rec = unix_us_to_ntp64((int64_t)s.t1_mono_us + DLY + B);
            r.xmt = unix_us_to_ntp64((int64_t)s.t1_mono_us + DLY + B - 1000);
        }
        if (c[i].order == 2)                                   /* server claims 5 ms of work in a 2 ms round trip */
            e = answer(&s, &r, 5000, 2000 - DLY - 5000);       /* t4 = t1 + 2 ms */
        else if (c[i].order == 3)
            e = answer(&s, &r, PROC, 2 * US);
        else if (c[i].zero) {
            uint8_t p[48];
            r.org = nonce;
            if (c[i].zero == 1) { r.rec = unix_us_to_ntp64((int64_t)s.t1_mono_us + B); r.xmt = 0; }
            else { r.rec = 0; r.xmt = unix_us_to_ntp64((int64_t)s.t1_mono_us + B); }
            build(p, &r); now_us += 2000;
            e = sntp_receive(&s, p, 48, SRV, 123, now_us);
        } else e = answer(&s, &r, PROC, DLY);
        CHECK(e == c[i].e, "T7 %s -> error %d (got %d)", c[i].what, (int)c[i].e, (int)e);
        CHECK(s.bad == bad0 + 1 && s.good == 1 && s.base_us == base0, "T7 %s: counted, clock not stepped", c[i].what);
        CHECK(!s.in_flight && s.next_mono_us > now_us, "T7 %s: wait ended, next poll scheduled", c[i].what);
    }
}

static void t8_unsolicited(void)
{
    sntp_t s; uint8_t p[48]; reply_t r = { 0, 4, 4, 2, "GPS", 0, 0, 1, 1, 1 };
    synced(&s);
    build(p, &r);
    CHECK(sntp_receive(&s, p, 48, SRV, 123, now_us + 10) == SNTP_E_ORIGIN && s.bad == 1 && s.last_err == SNTP_E_ORIGIN, "T8 unsolicited reply counted as origin");
}

static void t9_kod_rate(void)
{
    sntp_t s; uint8_t p[48]; reply_t r = { 0, 4, 4, 0, "RATE", 0, 0, 0, 0, 0 };
    uint64_t t;
    synced(&s);
    request(&s);
    CHECK(answer(&s, &r, PROC, DLY) == SNTP_E_KOD_RATE, "T9 KoD RATE recognised");
    CHECK(s.interval_s == 2 * SNTP_POLL_S && !s.in_flight && s.next_mono_us == now_us + 2ull * SNTP_POLL_S * US, "T9 interval doubled to %u s", s.interval_s);
    request(&s);
    t = now_us + (uint64_t)SNTP_TIMEOUT_MS * 1000u;
    sntp_poll(&s, t, 1, p);                              /* times out */
    CHECK(s.timeouts == 1 && s.interval_s == 2 * SNTP_POLL_S, "T9 a timeout keeps the KoD interval (got %u s)", s.interval_s);
    CHECK(s.next_mono_us == t + 2ull * SNTP_POLL_S * US, "T9 next attempt still 128 s later");
}

static void t10_kod_deny(void)
{
    sntp_t s; uint8_t p[48]; int64_t utc; uint32_t unc;
    reply_t r = { 0, 4, 4, 0, "DENY", 0, 0, 0, 0, 0 };
    /* after a sync: holdover */
    synced(&s);
    request(&s);
    CHECK(answer(&s, &r, PROC, DLY) == SNTP_E_KOD_DENY, "T10 KoD DENY recognised");
    CHECK(sntp_status(&s, now_us, &utc, &unc) == SNTP_DENIED && utc == (int64_t)now_us + B, "T10 denied, earlier sync free-runs");
    CHECK(sntp_poll(&s, now_us + 3600 * US, 1, p) == 0, "T10 no more requests to a denying server");
    CHECK(sntp_status(&s, s.last_sync_mono_us + (uint64_t)SNTP_HOLDOVER_MAX_S * US + US, &utc, &unc) == SNTP_DENIED && utc == 0,
          "T10 after the holdover bound the time is invalid");
    /* RSTR before any sync: no time at all */
    now_us = 10 * US; sntp_init(&s, SRV, now_us); request(&s);
    { reply_t rs = { 0, 4, 4, 0, "RSTR", 0, 0, 0, 0, 0 }; CHECK(answer(&s, &rs, PROC, DLY) == SNTP_E_KOD_DENY, "T10 RSTR = deny"); }
    CHECK(sntp_status(&s, now_us, &utc, &unc) == SNTP_DENIED && utc == 0, "T10 denied before any sync: wall time invalid");
}

static void t11_aging(void)
{
    sntp_t s; int64_t utc; uint32_t unc, unc0; uint64_t t0;
    synced(&s);
    t0 = s.last_sync_mono_us;
    sntp_status(&s, t0, &utc, &unc0);
    CHECK(sntp_status(&s, t0 + 3ull * SNTP_POLL_S * US, &utc, &unc) == SNTP_SYNCED, "T11 synced up to 3 poll intervals");
    CHECK(sntp_status(&s, t0 + 3ull * SNTP_POLL_S * US + 1, &utc, &unc) == SNTP_HOLDOVER, "T11 holdover after that");
    CHECK(sntp_status(&s, t0 + (uint64_t)SNTP_HOLDOVER_MAX_S * US, &utc, &unc) == SNTP_HOLDOVER, "T11 holdover up to 24 h");
    CHECK(unc == unc0 + (uint32_t)SNTP_HOLDOVER_MAX_S * SNTP_DRIFT_PPM, "T11 uncertainty grows 100 us per s (%u)", unc - unc0);
    CHECK(sntp_status(&s, t0 + (uint64_t)SNTP_HOLDOVER_MAX_S * US + 1, &utc, &unc) == SNTP_STALE, "T11 stale after 24 h");
    CHECK(utc == (int64_t)(t0 + (uint64_t)SNTP_HOLDOVER_MAX_S * US + 1) + B, "T11 the base itself never changes while aging");
    /* telemetry asks for its 1 s snapshot, which can be older than the last sync */
    CHECK(sntp_status(&s, t0 - 300000u, &utc, &unc) == SNTP_SYNCED && utc == (int64_t)(t0 - 300000u) + B && unc == unc0,
          "T11 a time just before the last sync is synced with age 0, not stale");
}

static void t12_rollovers(void)
{
    static const struct { int64_t at_s; const char *what; } c[] = {
        { ROLL36, "2036-02-07 NTP era rollover between T2 and T3" },
        { ROLL38, "2038-01-19 Unix 2^31 between T2 and T3" },
    };
    unsigned i;
    for (i = 0; i < 2; i++) {
        sntp_t s; int64_t utc; uint32_t unc; int64_t saveB = B;
        now_us = 10 * US; sntp_init(&s, SRV, now_us); request(&s);
        /* choose B so that T2 = rollover - 50 us and T3 = rollover + 50 us */
        B = c[i].at_s * US - 50 - (int64_t)s.t1_mono_us - DLY;
        CHECK(answer(&s, NULL, PROC, DLY) == SNTP_OK, "T12 %s: accepted", c[i].what);
        CHECK(sntp_status(&s, now_us, &utc, &unc) == SNTP_SYNCED && utc == (int64_t)now_us + B, "T12 %s: exact time", c[i].what);
        CHECK(s.last_delay_us == 2 * DLY, "T12 %s: delay not disturbed by the wrap (%u)", c[i].what, s.last_delay_us);
        /* and the next regular exchange, 64 s later, entirely inside the new era */
        request(&s);
        CHECK(good(&s) == SNTP_OK && sntp_status(&s, now_us, &utc, &unc) == SNTP_SYNCED && utc == (int64_t)now_us + B && s.last_step_us == 0,
              "T12 %s: next exchange consistent, no false step", c[i].what);
        B = saveB;
    }
}

int main(void)
{
    t1_conversions(); t2_request_format(); t3_backoff(); t4_good(); t5_step(); t6_keep_waiting();
    t7_end_wait(); t8_unsolicited(); t9_kod_rate(); t10_kod_deny(); t11_aging(); t12_rollovers();
    printf("test_sntp: %d checks, %d failures -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
