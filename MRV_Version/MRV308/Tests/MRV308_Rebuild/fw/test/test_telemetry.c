/* MRV308_Rebuild - host unit tests for fw/telemetry.c: the /api/s, /api/id and /api/ctr
 * documents and the 1 s acquisition behind them (WEB-05, MON-01..10, TIME-02/03; test W-7).
 * STATUS: written offline 2026-12-04, not compiled, not run. Plain C99:
 *   gcc -std=c99 -Wall -Wextra -O1 -I.. test_telemetry.c ../telemetry.c ../calib.c ../sntp.c ../jsonw.c -o test_telemetry
 *
 * telemetry.c runs unchanged with the real calibration conversions (calib.c), the real SNTP
 * state logic (sntp.c), the real JSON writer and the real /api/meta (api_meta.inc). The FPGA
 * registers, the ADC and the current-job renderer are stubs. Documents are rendered into the
 * HTTP body area (1176 bytes) exactly as http.c does, parsed, and read back by path.
 * The analog cases use a physical model: true VDDA 3.298 V, VREFINT 1.212 V (nominal 1.200),
 * a board-input divider of 4.92 with a 30 mV offset, the GD32 typical temperature curve.
 *
 *  V1  every document is valid JSON and fits the body area, typical and worst case
 *  V2  VDDA = VREFINT x 4095 / raw17 (not VREFINT itself); node voltages are "est" until
 *      VREFINT is calibrated, then "ok" within 1 mV
 *  V3  board input voltage: "na" without a fit, within 6 mV of the truth with one,
 *      independent of the VDDA calibration, "fault" when its inputs fail
 *  V4  GD32 temperature: typical formula "uncal", offset "ok", centi-degree scale
 *  V5  ADC faults and full-scale inputs: value and raw null, never a number
 *  V6  time block in every SNTP state, including a sync newer than the snapshot
 *  V7  64-bit counters, 24/32-bit wraps, MAC rates, slow-path busy, poll gaps, FPGA restart
 *  V8  link: PHY fault -> nothing known, link down -> no speed or duplex
 *  V9  /api/id: MAC, FPGA build and static occupation, reset cause, network, calibration record
 *  V10 every rendered value agrees with /api/meta (the check_telemetry_schema.py rules) */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include "telemetry.h"
#include "fpga_link.h"
#include "hal.h"
#include "jobs.h"
#include "calib.h"
#include "pico.h"
#include "spiflash.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define BODY_AREA 1176                 /* http.c RESP_MAX - BODY_OFF */

/* --------------------------------------------------------------------- FPGA model */
static uint64_t up_us = 5000000, snap_us = 4500000;
static uint8_t  clk_status = 0x05;
static uint32_t build_id = 0x5A17C0DEu, build_unix = 1796000000u, features = 0x00031F40u, static2 = 0x0A020007u;
static uint32_t ctr_raw[25];
static uint8_t  dhcp[68];               /* 0x0140..0x0183: state block + 6 DHCP counters */
static uint32_t icmp_raw[5];
uint64_t fpga_rd64(uint16_t a) { return a == FR_UPTIME ? up_us : a == FR_SNAP_UPTIME ? snap_us : 0; }
uint32_t fpga_rd32(uint16_t a)
{
    return a == FR_BUILD_ID ? build_id : a == FR_BUILD_UNIX ? build_unix : a == FR_FEATURES ? features : a == FR_STATIC2 ? static2 : 0;
}
uint8_t fpga_rd8(uint16_t a) { return a == FR_CLOCK ? clk_status : 0; }
void fpga_read(uint16_t a, uint8_t *b, size_t n)
{
    size_t i;
    memset(b, 0, n);
    if (a == FR_COUNTERS) for (i = 0; i < 25 && 4 * i + 3 < n; i++) {
        b[4 * i] = (uint8_t)(ctr_raw[i] >> 24); b[4 * i + 1] = (uint8_t)(ctr_raw[i] >> 16);
        b[4 * i + 2] = (uint8_t)(ctr_raw[i] >> 8); b[4 * i + 3] = (uint8_t)ctr_raw[i];
    }
    if (a == FR_DHCP_STATE) memcpy(b, dhcp, n < sizeof dhcp ? n : sizeof dhcp);
    if (a == FR_ICMP_CNT) for (i = 0; i < 5 && 4 * i + 3 < n; i++) {
        b[4 * i] = (uint8_t)(icmp_raw[i] >> 24); b[4 * i + 1] = (uint8_t)(icmp_raw[i] >> 16);
        b[4 * i + 2] = (uint8_t)(icmp_raw[i] >> 8); b[4 * i + 3] = (uint8_t)icmp_raw[i];
    }
}
void fpga_snapshot(void) { }
static void put_be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* --------------------------------------------------------------------- MCU stubs */
static uint32_t rst_flags = (1u << 27) | (1u << 26);
uint32_t hal_reset_flags(void) { return rst_flags; }
static uint32_t ms_now = 100000;
uint32_t hal_ms(void) { return ms_now; }
uint8_t  hal_cpu_busy_pct(void) { return 37; }
uint32_t hal_stack_free_min(void) { return 1234; }
static struct { uint16_t mean, mx; int8_t err; } adc[32];
int adc_sample(unsigned ch, unsigned n, uint16_t *mean, uint16_t *mn, uint16_t *mx)
{
    (void)n; ch &= 31;
    *mean = adc[ch].mean; *mn = (uint16_t)(adc[ch].mean > 2 ? adc[ch].mean - 2 : 0);
    *mx = adc[ch].mx ? adc[ch].mx : (uint16_t)(adc[ch].mean + 2 > 4095 ? 4095 : adc[ch].mean + 2);
    return adc[ch].err;
}
void uart_puts(const char *s) { (void)s; }
void hal_wdt_kick(void) { }
int cal_save(cal_t *c) { (void)c; return 0; }
uint32_t jobs_boot_id(void) { return 41; }
/* MON-10 inputs: store.c's scan result and capacity rule (tested in test_store S13), Flash error
 * counters, journal occupation */
flash_stat_t flash_stat;
slot_info_t slot_info;                         /* store.c: header of the booted FPGA slot */
uint32_t spiflash_err[SF_ERR_N];
uint32_t flash_bytes_from_jedec(uint32_t j) { return j == 0xC84016u ? 4194304u : j == 0xEF4018u ? 16777216u : 0; }
static uint32_t occ_now[4];
void jobs_journal_occ(uint32_t o[4]) { memcpy(o, occ_now, sizeof occ_now); }
static int job_big;
void jobs_render_current(jw_t *w)            /* {"id":5,"state":"running"}: 26 B, or 260 B (docs/03) */
{
    int i;
    jw_obj(w); jw_key(w, "id"); jw_u64(w, 5); jw_key(w, "state"); jw_str(w, "running");
    if (job_big) { jw_key(w, "pad"); jw_ch(w, '"'); for (i = 0; i < 225; i++) jw_ch(w, 'x'); jw_ch(w, '"'); }
    jw_end(w);
}

/* --------------------------------------------------------------------- JSON reading */
static const char *ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++; return p; }
static int dig(char c) { return c >= '0' && c <= '9'; }
static const char *skip_str(const char *p)          /* p at '"' -> after the closing quote */
{
    p++;
    while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
    return *p ? p + 1 : p;
}
static const char *skip_val(const char *p)
{
    p = ws(p);
    if (*p == '"') return skip_str(p);
    if (*p == '{' || *p == '[') {
        int d = 0;
        for (; *p; p++) {
            if (*p == '"') { p = skip_str(p) - 1; continue; }
            if (*p == '{' || *p == '[') d++;
            else if ((*p == '}' || *p == ']') && --d == 0) return p + 1;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ') p++;
    return p;
}
static const char *member(const char *obj, const char *key, size_t kl)
{
    const char *p = ws(obj);
    if (*p != '{') return NULL;
    p = ws(p + 1);
    while (*p == '"') {
        const char *k = p + 1, *e = skip_str(p);
        p = ws(e);
        if (*p != ':') return NULL;
        p = ws(p + 1);
        if ((size_t)(e - 1 - k) == kl && !strncmp(k, key, kl)) return p;
        p = ws(skip_val(p));
        if (*p != ',') break;
        p = ws(p + 1);
    }
    return NULL;
}
static const char *element(const char *arr, int idx)
{
    const char *p = ws(arr);
    if (*p != '[') return NULL;
    p = ws(p + 1);
    if (*p == ']') return NULL;
    for (;;) {
        if (idx-- == 0) return p;
        p = ws(skip_val(p));
        if (*p != ',') return NULL;
        p = ws(p + 1);
    }
}
/* value at a path such as "time.state", "sens.vdda[2]", "net.dhcp.lease"; NULL if absent */
static const char *jp(const char *doc, const char *path)
{
    const char *p = doc, *s = path;
    while (p && *s) {
        if (*s == '[') {
            p = element(p, atoi(s + 1));
            s = strchr(s, ']'); if (!s) return NULL;
            s++; if (*s == '.') s++;
            continue;
        }
        { size_t n = strcspn(s, ".["); p = member(p, s, n); s += n; if (*s == '.') s++; }
    }
    return p;
}
static int has(const char *d, const char *path) { return jp(d, path) != NULL; }
static int is_null(const char *d, const char *path) { const char *p = jp(d, path); return p && !strncmp(p, "null", 4); }
static double num(const char *d, const char *path)
{
    const char *p = jp(d, path);
    return (p && (dig(*p) || *p == '-')) ? strtod(p, NULL) : NAN;
}
static int str_is(const char *d, const char *path, const char *v)   /* raw (escaped) string compare */
{
    const char *p = jp(d, path); size_t n = strlen(v);
    return p && *p == '"' && !strncmp(p + 1, v, n) && p[n + 1] == '"';
}
static const char *str_of(const char *d, const char *path)         /* raw string value, "" if none */
{
    static char b[8][128]; static int k; const char *p = jp(d, path), *e; char *o = b[k++ & 7];
    o[0] = 0;
    if (!p || *p != '"') return o;
    e = skip_str(p) - 1;
    if (e - p - 1 < 127) { memcpy(o, p + 1, (size_t)(e - p - 1)); o[e - p - 1] = 0; }
    return o;
}
static int keys_of(const char *obj, char k[][32], int max)
{
    const char *p; int n = 0;
    if (!obj) return -1;
    p = ws(obj);
    if (*p != '{') return -1;
    p = ws(p + 1);
    while (*p == '"' && n < max) {
        const char *s = p + 1, *e = skip_str(p); size_t l = (size_t)(e - 1 - s);
        if (l > 31) l = 31;
        memcpy(k[n], s, l); k[n][l] = 0; n++;
        p = ws(e); if (*p != ':') return -1;
        p = ws(skip_val(ws(p + 1)));
        if (*p != ',') break;
        p = ws(p + 1);
    }
    return n;
}
/* full syntax check */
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
    return p;
}
static const char *jv_val(const char *p, int d)
{
    p = ws(p);
    if (d > 32) return NULL;
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']'; int obj = *p == '{';
        p = ws(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (obj) { p = jv_str(ws(p)); if (!p) return NULL; p = ws(p); if (*p++ != ':') return NULL; }
            p = jv_val(p, d + 1); if (!p) return NULL;
            p = ws(p);
            if (*p == ',') { p++; continue; }
            return *p == close ? p + 1 : NULL;
        }
    }
    if (*p == '"') return jv_str(p);
    if (!strncmp(p, "true", 4) || !strncmp(p, "null", 4)) return p + 4;
    if (!strncmp(p, "false", 5)) return p + 5;
    return jv_num(p);
}
static int json_valid(const char *s) { const char *e = jv_val(s, 0); return e && *ws(e) == 0; }

/* --------------------------------------------------------------------- rendering */
static config_t cfg; static cal_t cal; static sntp_t ntp;
static char DS[BODY_AREA], DI[BODY_AREA], DC[BODY_AREA];
static size_t s_len, i_len, c_len;
static int s_bad, i_bad, c_bad;
static const char *render_s(const cal_t *c)
{ jw_t w; jw_init(&w, DS, sizeof DS); telemetry_render(&w, c, &ntp, &cfg); s_len = w.n; s_bad = w.bad; return DS; }
static const char *render_id(const cal_t *c)
{ jw_t w; jw_init(&w, DI, sizeof DI); telemetry_render_id(&w, &cfg, c); i_len = w.n; i_bad = w.bad; return DI; }
static const char *render_ctr(void)
{ jw_t w; jw_init(&w, DC, sizeof DC); telemetry_render_counters(&w); c_len = w.n; c_bad = w.bad; return DC; }
static const char *render_ctr2(void)
{ jw_t w; jw_init(&w, DC, sizeof DC); telemetry_render_proto(&w); c_len = w.n; c_bad = w.bad; return DC; }

/* physical model */
#define VDDA_MV 3298.0
#define VREF_MV 1212.0
static uint16_t raw_of(double mv) { double r = 4095.0 * mv / VDDA_MV; return (uint16_t)(r > 4095.0 ? 4095.0 : r + 0.5); }
static void set_ch(adc_ch_t *c, uint16_t mean) { c->mean = mean; c->mn = (uint16_t)(mean - 2); c->mx = (uint16_t)(mean + 2 > 4095 ? 4095 : mean + 2); c->err = 0; }
static void board(double vin_mv, double t_c)
{
    set_ch(&tm.a_vref, raw_of(VREF_MV));
    set_ch(&tm.a_pa2, raw_of((vin_mv - 30.0) / 4.92));
    set_ch(&tm.a_pb0, raw_of(400.0));
    set_ch(&tm.a_pb1, raw_of(1650.0));
    set_ch(&tm.a_temp, raw_of(1440.0 - (t_c - 25.0) * 4.08));
}
static void reset_all(void)
{
    telemetry_init();
    memset(&cal, 0, sizeof cal); memset(&ntp, 0, sizeof ntp); memset(&cfg, 0, sizeof cfg);
    cfg.mac[0] = 0x02; cfg.mac[1] = 0x98; cfg.mac[2] = 0xa6; cfg.mac[3] = 0x2a; cfg.mac[4] = 0x45; cfg.mac[5] = 0xdf;
    cfg.tz_offset_min = 180;
    tm.now_us = 4500000; tm.adc_t = 4500000; up_us = 5000000;
    tm.phy_ok = 1; tm.link = 1; tm.speed = 2; tm.fdx = 1;
    job_big = 0;
    board(5000.0, 35.0);
    pico_reset(); ms_now = 100000;
    memset(&flash_stat, 0, sizeof flash_stat); memset(spiflash_err, 0, sizeof spiflash_err);
    flash_stat.jedec = 0xC84016u; flash_stat.rec[0] = 3; flash_stat.rec[1] = 3; flash_stat.rec[2] = 1;
    flash_stat.have_manifest = 1; flash_stat.active = 0; flash_stat.slot_state[0] = SLOT_CONFIRMED; flash_stat.slot_len[0] = 182203u;
    flash_stat.web = WEB_OK; flash_stat.web_len = 21480u;
    memset(&slot_info, 0, sizeof slot_info);
    occ_now[0] = 37; occ_now[1] = 0; occ_now[2] = 12; occ_now[3] = 1;
}
static void cal_vdda(cal_t *c) { c->flags |= CAL_F_VDDA; c->vrefint_mv = (uint16_t)VREF_MV; }
static void cal_pa2(cal_t *c)                      /* the fit "cal pa2" would store for this board */
{
    c->flags |= CAL_F_PA2; c->npts = 2;
    c->pa2_k_q16 = (uint32_t)(4.92 * VREF_MV * 65536.0 + 0.5);   /* Vin = K x ratio + b, K = divider x VREFINT */
    c->pa2_off_mv = 30;
}
static double mv_of(const char *d, const char *key) { char p[48]; snprintf(p, sizeof p, "sens.%s[0]", key); return num(d, p) * 1000.0; }
static const char *q_of(const char *d, const char *key) { char p[48]; snprintf(p, sizeof p, "sens.%s[2]", key); return str_of(d, p); }
static const char *cal_of(const char *d, const char *key) { char p[48]; snprintf(p, sizeof p, "sens.%s[3]", key); return str_of(d, p); }
static int all_null(const char *d, const char *key)
{
    char p0[48], p1[48]; snprintf(p0, sizeof p0, "sens.%s[0]", key); snprintf(p1, sizeof p1, "sens.%s[1]", key);
    return is_null(d, p0) && is_null(d, p1);
}

/* --------------------------------------------------------------------- V10 helper: /api/meta rules */
static const char *meta(void) { return telemetry_meta_json; }
static void schema(const char *d, const char *label)
{
    static const char *const top[] = { "t", "now", "disc", "time", "ip", "src", "link", "rate", "fpga", "mcu", "sens", "job" };
    char k[40][32], mk[40][32], p[96]; int n, m, i, j;
    const char *st;
    CHECK(json_valid(d), "%s: /api/s is valid JSON", label);
    n = keys_of(d, k, 40);
    CHECK(n == 12, "%s: /api/s has the 12 documented keys (%d)", label, n);
    for (i = 0; i < n; i++) {
        int f = 0;
        for (j = 0; j < 12; j++) f |= !strcmp(k[i], top[j]);
        CHECK(f, "%s: undocumented key %s", label, k[i]);
    }
    CHECK(num(d, "t") <= num(d, "now"), "%s: t <= now", label);
    st = str_of(d, "time.state");
    snprintf(p, sizeof p, "time_states.%s", st);
    CHECK(has(meta(), p), "%s: time state %s described in meta", label, st);
    CHECK(has(d, "time.utc_us") && (is_null(d, "time.utc_us") ||
          !strcmp(st, "synced") || !strcmp(st, "holdover") || !strcmp(st, "denied")), "%s: utc_us only when the time is usable", label);
    for (i = 0; i < 2; i++) {
        snprintf(p, sizeof p, "q.%s", str_of(d, i ? "fpga.q" : "rate.q"));
        CHECK(has(meta(), p), "%s: %s quality in meta", label, i ? "fpga" : "rate");
    }
    n = keys_of(jp(d, "sens"), k, 40);
    for (i = 0; i < n; i++) {
        const char *q, *c;
        if (!strcmp(k[i], "t")) continue;
        snprintf(p, sizeof p, "sens.%.31s", k[i]);
        CHECK(has(meta(), p), "%s: sens.%s has metadata", label, k[i]);
        snprintf(p, sizeof p, "sens.%.31s[4]", k[i]);
        CHECK(!has(d, p), "%s: sens.%s has exactly 4 elements", label, k[i]);
        q = q_of(d, k[i]); c = cal_of(d, k[i]);
        snprintf(p, sizeof p, "q.%s", q);
        CHECK(*q && has(meta(), p), "%s: sens.%s quality %s described", label, k[i], q);
        if (!strcmp(q, "fault") || !strcmp(q, "na")) CHECK(all_null(d, k[i]), "%s: sens.%s %s -> value and raw null", label, k[i], q);
        else { snprintf(p, sizeof p, "sens.%.31s[0]", k[i]); CHECK(!isnan(num(d, p)), "%s: sens.%s %s has a value", label, k[i], q); }
        if (!strcmp(q, "na")) { snprintf(p, sizeof p, "sens.%.31s.na", k[i]); CHECK(has(meta(), p), "%s: sens.%s na reason in meta", label, k[i]); }
        snprintf(p, sizeof p, "sens.%.31s[3]", k[i]);
        if (!is_null(d, p)) { char mp[64]; snprintf(mp, sizeof mp, "cal.%s", c); CHECK(*c && has(meta(), mp), "%s: calibration id %s described", label, c); }
    }
    m = keys_of(jp(meta(), "sens"), mk, 40);
    for (i = 0; i < m; i++) { snprintf(p, sizeof p, "sens.%.31s", mk[i]); CHECK(has(d, p), "%s: meta sens.%s is rendered", label, mk[i]); }
    m = keys_of(jp(meta(), "na"), mk, 40);
    for (i = 0; i < m; i++) { snprintf(p, sizeof p, "sens.%.31s", mk[i]); CHECK(!has(d, p), "%s: fixed N/A %s never rendered as a value", label, mk[i]); }
}

/* ===================================================================== tests */
static void v1_fit(void)
{
    int i;
    reset_all();
    render_s(&cal); render_id(&cal); render_ctr();
    CHECK(!s_bad && json_valid(DS), "V1 /api/s typical: valid, %u B", (unsigned)s_len);
    CHECK(!i_bad && json_valid(DI), "V1 /api/id typical: valid, %u B", (unsigned)i_len);
    CHECK(!c_bad && json_valid(DC), "V1 /api/ctr typical: valid, %u B", (unsigned)c_len);
    CHECK(json_valid(telemetry_meta_json) && telemetry_meta_len == strlen(telemetry_meta_json), "V1 /api/meta valid, %u B", telemetry_meta_len);

    /* worst case: longest number, string and null forms everywhere */
    tm.now_us = up_us = 0xFFFFFFFFFFFFull; tm.adc_t = tm.now_us; tm.discontinuity = 1;
    ntp.state = SNTP_SYNCED; ntp.good = ntp.bad = ntp.timeouts = 0xFFFFFFFFu; ntp.last_err = SNTP_E_KOD_DENY;
    ntp.server_ip = 0xFFFFFFFFu; ntp.stratum = 15; cfg.tz_offset_min = -720;
    ntp.last_sync_mono_us = tm.now_us - 86400ull * 1000000u;          /* holdover limit */
    ntp.base_us = 1500000000000000LL; ntp.base_uncert_us = 4000000000u; ntp.last_delay_us = 1000000u; ntp.last_step_us = -1000000000000LL;
    tm.ip = 0xFFFFFFFFu; tm.addr_source = 2; tm.phy_ok = 0;
    tm.rx_bps = tm.tx_bps = 0xFFFFFFFFu; tm.clock_status = 15; tm.slow_busy_permille = 1000;
    tm.cpu_busy = 100; tm.stack_free = 8192;
    set_ch(&tm.a_vref, 1000); set_ch(&tm.a_pa2, 4094); set_ch(&tm.a_pb0, 4094); set_ch(&tm.a_pb1, 4094); set_ch(&tm.a_temp, 4094);
    tm.a_pa2.mx = tm.a_pb0.mx = tm.a_pb1.mx = tm.a_temp.mx = 4094;
    cal.flags = CAL_F_PA2; cal.npts = 4; cal.pa2_k_q16 = 700000000u; cal.pa2_off_mv = -30000;
    job_big = 1;
    render_s(&cal);
    CHECK(!s_bad && json_valid(DS), "V1 /api/s worst case fits: %u of %d B", (unsigned)s_len, BODY_AREA - 1);
    CHECK(str_is(DS, "time.state", "holdover") && !is_null(DS, "time.utc_us"), "V1 worst case includes the full time block");

    for (i = 0; i < 25; i++) tm.c[i].total = 0xFFFFFFFFFFFFFFFFull;
    render_ctr();
    CHECK(!c_bad && json_valid(DC), "V1 /api/ctr worst case (25 x 20 digits) fits: %u B", (unsigned)c_len);

    build_id = build_unix = 0xFFFFFFFFu; features = 0xFFFFFFFFu; static2 = 0xFFFFFFFFu; rst_flags = 1u << 26;
    telemetry_init();
    tm.ip = tm.mask = tm.gw = tm.dns = tm.ntp = tm.server = 0xFFFFFFFFu; tm.addr_source = 2; tm.dhcp_state = 255;
    tm.lease = tm.lease_left = 0xFFFFFFFFu; tm.phy_raw = 0xFFFF; cfg.ntp_server = 0xFFFFFFFFu;
    cal.version = 0xFFFF; cal.flags = 7; cal.npts = 4; cal.pa2_resid_mv = 0xFFFF; cal.saved_utc_us = 9000000000000000000LL;
    memset(cal.note, '"', sizeof cal.note);                           /* every character escaped */
    pico.seen = 1; pico.at_ms = ms_now; memcpy(pico.ver, "WWWWWWWWWWWWWWW", 16);
    pico.clk_hz = pico.activity = pico.ram_free = pico.ok = pico.bad = 0xFFFFFFFFu; pico.usb = 1;
    flash_stat.jedec = 0xEF4018u; flash_stat.slot_state[0] = flash_stat.slot_state[1] = 255;   /* "unexpected": longest form */
    flash_stat.slot_len[0] = flash_stat.slot_len[1] = flash_stat.web_len = 0xFFFFFFFFu; flash_stat.web = WEB_BAD_CRC;
    memset(occ_now, 0xFF, sizeof occ_now); memset(spiflash_err, 0xFF, sizeof spiflash_err);
    slot_info.valid = 1; slot_info.kind = SLOT_KIND_DIAG;                     /* "img":"diag" (longest) */
    render_id(&cal);
    CHECK(!i_bad && json_valid(DI), "V1 /api/id worst case fits: %u B", (unsigned)i_len);
    printf("info: worst case /api/s %u B, /api/id %u B, /api/ctr %u B\n", (unsigned)s_len, (unsigned)i_len, (unsigned)c_len);
    build_id = 0x5A17C0DEu; build_unix = 1796000000u; features = 0x00031F40u; static2 = 0x0A020007u; rst_flags = (1u << 27) | (1u << 26);
}

static void v2_vdda_nodes(void)
{
    const char *d;
    reset_all();
    d = render_s(&cal);
    CHECK(fabs(mv_of(d, "vdda") - 1200.0 * 4095 / raw_of(VREF_MV)) < 1.0 && mv_of(d, "vdda") > 3000,
          "V2 VDDA from the nominal reference is about 3.265 V, not VREFINT (got %.3f V)", mv_of(d, "vdda") / 1000);
    CHECK(!strcmp(q_of(d, "vdda"), "est") && !strcmp(cal_of(d, "vdda"), "vref-nominal") && num(d, "sens.vdda[1]") == raw_of(VREF_MV),
          "V2 VDDA est / vref-nominal / raw17");
    CHECK(!strcmp(q_of(d, "pa2"), "est") && !strcmp(q_of(d, "pb0"), "est") && !strcmp(q_of(d, "rt1_node"), "est"),
          "V2 node voltages on the nominal reference are est, not ok (pa2 %s)", q_of(d, "pa2"));
    cal_vdda(&cal); board(30.0 + 4.92 * 1000.0, 35.0);                 /* PA2 node at exactly 1.000 V */
    d = render_s(&cal);
    CHECK(fabs(mv_of(d, "vdda") - VDDA_MV) <= 2.0, "V2 calibrated VDDA within 2 mV of 3.298 V (%.3f)", mv_of(d, "vdda") / 1000);
    CHECK(!strcmp(q_of(d, "vdda"), "ok") && !strcmp(cal_of(d, "vdda"), "vref-cal"), "V2 calibrated VDDA ok / vref-cal");
    CHECK(fabs(mv_of(d, "pa2") - 1000.0) <= 1.0 && !strcmp(q_of(d, "pa2"), "ok") && !strcmp(cal_of(d, "pa2"), "vref-cal"),
          "V2 calibrated PA2 node 1.000 V within 1 mV (%.3f)", mv_of(d, "pa2") / 1000);
    CHECK(fabs(mv_of(d, "pb0") - 400.0) <= 1.0 && fabs(mv_of(d, "rt1_node") - 1650.0) <= 1.0, "V2 PB0 0.400 V, RT1 node 1.650 V");
    CHECK(num(d, "sens.t") == 4500000, "V2 sens.t is the ADC sample time");
}

static void v3_vin(void)
{
    const char *d; int v;
    reset_all();
    d = render_s(&cal);
    CHECK(!strcmp(q_of(d, "vin"), "na") && all_null(d, "vin") && is_null(d, "sens.vin[3]"), "V3 no fit -> vin na, all null");
    cal_pa2(&cal);
    for (v = 4000; v <= 6000; v += 250) {
        board(v, 35.0); d = render_s(&cal);
        CHECK(fabs(mv_of(d, "vin") - v) <= 6.0 && !strcmp(q_of(d, "vin"), "ok") && !strcmp(cal_of(d, "vin"), "pa2-div"),
              "V3 vin %d mV within 6 mV (%.0f)", v, mv_of(d, "vin"));
    }
    board(5000, 35.0); d = render_s(&cal);
    { double a = mv_of(d, "vin"); cal_vdda(&cal); d = render_s(&cal);
      CHECK(mv_of(d, "vin") == a, "V3 vin does not change when VDDA is calibrated (ratiometric)"); }
    CHECK(num(d, "sens.vin[1]") == tm.a_pa2.mean, "V3 vin raw is the PA2 conversion");
    tm.a_pa2.err = -2; d = render_s(&cal);
    CHECK(!strcmp(q_of(d, "vin"), "fault") && all_null(d, "vin") && !strcmp(cal_of(d, "vin"), "pa2-div"), "V3 PA2 fault -> vin fault");
    board(5000, 35.0); cal.npts = 1; d = render_s(&cal);
    CHECK(!strcmp(q_of(d, "vin"), "fault") && all_null(d, "vin"), "V3 a fit flag with < 2 points is never used");
}

static void v4_tmcu(void)
{
    const char *d;
    reset_all(); cal_vdda(&cal);
    d = render_s(&cal);
    CHECK(fabs(num(d, "sens.tmcu[0]") - 35.0) <= 0.5 && !strcmp(q_of(d, "tmcu"), "uncal") && !strcmp(cal_of(d, "tmcu"), "typical-formula"),
          "V4 35 C by the typical formula, uncal (%.2f)", num(d, "sens.tmcu[0]"));
    board(5000, 25.0); d = render_s(&cal);
    CHECK(fabs(num(d, "sens.tmcu[0]") - 25.0) <= 0.5, "V4 25 C (%.2f)", num(d, "sens.tmcu[0]"));
    board(5000, 35.0); cal.flags |= CAL_F_TMCU; cal.tmcu_offset_cdeg = -300; d = render_s(&cal);
    CHECK(fabs(num(d, "sens.tmcu[0]") - 32.0) <= 0.5 && !strcmp(q_of(d, "tmcu"), "ok") && !strcmp(cal_of(d, "tmcu"), "tmcu-offset"),
          "V4 offset applied, ok / tmcu-offset (%.2f)", num(d, "sens.tmcu[0]"));
    { const char *p = jp(d, "sens.tmcu[0]"); const char *dot = p ? strchr(p, '.') : NULL;
      CHECK(dot && dig(dot[1]) && dig(dot[2]) && !dig(dot[3]), "V4 two decimals (centi-degrees)"); }
}

static void v5_faults(void)
{
    static const char *const keys[] = { "vdda", "pa2", "pb0", "rt1_node", "tmcu" };
    const char *d; unsigned i;
    reset_all(); cal_vdda(&cal); cal_pa2(&cal);
    tm.a_vref.err = -2; d = render_s(&cal);
    for (i = 0; i < 5; i++) CHECK(!strcmp(q_of(d, keys[i]), "fault") && all_null(d, keys[i]), "V5 VREFINT fault -> %s fault, null", keys[i]);
    CHECK(!strcmp(q_of(d, "vin"), "fault") && all_null(d, "vin"), "V5 VREFINT fault -> vin fault");
    schema(d, "V5 vref fault");
    reset_all(); tm.a_vref.mean = 0; d = render_s(&cal);
    CHECK(!strcmp(q_of(d, "vdda"), "fault") && !strcmp(q_of(d, "pa2"), "fault"), "V5 raw17 = 0 -> fault, no division by zero");
    reset_all(); cal_pa2(&cal); tm.a_pb0.err = -1; tm.a_temp.err = -1; d = render_s(&cal);
    CHECK(!strcmp(q_of(d, "pb0"), "fault") && all_null(d, "pb0") && !strcmp(q_of(d, "tmcu"), "fault") && all_null(d, "tmcu")
          && !strcmp(q_of(d, "pa2"), "est") && !strcmp(q_of(d, "vin"), "ok"), "V5 one channel's fault stays on that channel");
    reset_all(); cal_pa2(&cal); set_ch(&tm.a_pa2, 4095); d = render_s(&cal);
    CHECK(!strcmp(q_of(d, "pa2"), "fault") && all_null(d, "pa2") && !strcmp(q_of(d, "vin"), "fault"),
          "V5 PA2 at full scale -> fault (a clipped reading is not a value): pa2 %s, vin %s", q_of(d, "pa2"), q_of(d, "vin"));
    reset_all(); tm.a_pb1.mx = 4095; d = render_s(&cal);
    CHECK(!strcmp(q_of(d, "rt1_node"), "fault"), "V5 a single full-scale sample in the average -> fault");
    schema(d, "V5 full scale");
}

static void v6_time(void)
{
    const char *d;
    reset_all();
    tm.now_us = 100000000; up_us = 100400000;
    ntp.server_ip = 0xC0A80101u; ntp.stratum = 2; ntp.good = 3; ntp.bad = 1; ntp.timeouts = 2; ntp.last_err = SNTP_E_ORIGIN;
    d = render_s(&cal);
    CHECK(str_is(d, "time.state", "unsynced") && is_null(d, "time.utc_us") && !has(d, "time.age_s"), "V6 unsynced: no wall time");
    CHECK(num(d, "time.cnt[0]") == 3 && num(d, "time.cnt[1]") == 1 && num(d, "time.cnt[2]") == 2 && num(d, "time.cnt[3]") == SNTP_E_ORIGIN,
          "V6 cnt = [good, rejected, timeouts, last_err]");
    CHECK(str_is(d, "time.server", "192.168.1.1") && num(d, "time.stratum") == 2 && num(d, "time.tz_min") == 180, "V6 server, stratum, tz");
    schema(d, "V6 unsynced");
    ntp.state = SNTP_SYNCED; ntp.base_us = 1796300000000000LL; ntp.base_uncert_us = 800; ntp.last_delay_us = 1500; ntp.last_step_us = -250;
    ntp.last_sync_mono_us = 95000000;
    d = render_s(&cal);
    CHECK(str_is(d, "time.state", "synced") && num(d, "time.utc_us") == (double)(100000000LL + 1796300000000000LL)
          && num(d, "time.age_s") == 5 && num(d, "time.unc_us") == 800 + 5 * SNTP_DRIFT_PPM && num(d, "time.step_us") == -250
          && num(d, "time.delay_us") == 1500, "V6 synced: utc of the snapshot, age, uncertainty, step");
    schema(d, "V6 synced");
    ntp.last_sync_mono_us = 100300000;                                 /* synced 0.3 s after the snapshot */
    d = render_s(&cal);
    CHECK(str_is(d, "time.state", "synced") && !is_null(d, "time.utc_us") && num(d, "time.age_s") == 0 && num(d, "time.unc_us") == 800,
          "V6 a sync newer than the snapshot: synced, age 0 (got %s, age %.0f)", str_of(d, "time.state"), num(d, "time.age_s"));
    tm.now_us = 4000000000ull; up_us = tm.now_us + 1; ntp.last_sync_mono_us = 400000000;  /* 3600 s */
    d = render_s(&cal);
    CHECK(str_is(d, "time.state", "holdover") && num(d, "time.age_s") == 3600 && num(d, "time.unc_us") == 800 + 3600 * SNTP_DRIFT_PPM,
          "V6 holdover after 1 h, uncertainty grows 100 ppm");
    schema(d, "V6 holdover");
    tm.now_us = 200000000000ull; up_us = tm.now_us + 1; ntp.last_sync_mono_us = 10000000;
    d = render_s(&cal);
    CHECK(str_is(d, "time.state", "stale") && is_null(d, "time.utc_us"), "V6 stale after 2 days: no wall time");
    tm.now_us = 1000000000ull; up_us = tm.now_us + 1; ntp.last_sync_mono_us = 400000000; ntp.state = SNTP_DENIED;
    d = render_s(&cal);
    CHECK(str_is(d, "time.state", "denied") && !is_null(d, "time.utc_us") && num(d, "time.age_s") == 600, "V6 denied after a sync: holdover time");
    schema(d, "V6 denied");
    ntp.good = 0; d = render_s(&cal);
    CHECK(str_is(d, "time.state", "denied") && is_null(d, "time.utc_us"), "V6 denied without a sync: no wall time");
    CHECK(num(d, "now") == (double)up_us && num(d, "t") == (double)tm.now_us, "V6 t = snapshot, now = render time");
}

static void set_raw(unsigned i, uint32_t v) { ctr_raw[i] = v; }
static void v7_counters(void)
{
    const char *d;
    memset(ctr_raw, 0, sizeof ctr_raw); memset(dhcp, 0, sizeof dhcp);
    reset_all(); tm.now_us = 0;                                       /* before the first poll */
    dhcp[0] = 3; dhcp[1] = 1; put_be(dhcp + 4, 0xC0A8013Cu); put_be(dhcp + 8, 0xFFFFFF00u); put_be(dhcp + 12, 0xC0A80101u);
    put_be(dhcp + 16, 0x08080808u); put_be(dhcp + 20, 0xC0A80102u); put_be(dhcp + 24, 0xC0A80101u);
    put_be(dhcp + 28, 86400); put_be(dhcp + 40, 1234);
    adc[2].mean = 1242; adc[8].mean = 497; adc[9].mean = 2049; adc[16].mean = 1737; adc[17].mean = 1505;
    set_raw(0, 100); set_raw(1, 0xFFFFFF00u); set_raw(2, 0xFFFFF0); set_raw(5, 50); set_raw(6, 5000); set_raw(22, 1000);
    snap_us = 1000000; telemetry_poll_1s();
    CHECK(tm.discontinuity == 1 && tm.c[0].total == 100 && tm.c[1].total == 0xFFFFFF00u && tm.rx_bps == 0, "V7 first poll: totals = raw, disc");
    CHECK(tm.ip == 0xC0A8013Cu && tm.dhcp_state == 3 && tm.addr_source == 1 && tm.lease == 86400 && tm.lease_left == 1234 && tm.dns == 0x08080808u,
          "V7 DHCP block decoded");
    CHECK(tm.a_pa2.mean == 1242 && tm.a_vref.mean == 1505 && tm.a_temp.mean == 1737 && tm.adc_t == 1000000 && tm.cpu_busy == 37 && tm.stack_free == 1234,
          "V7 ADC channels 2/8/9/16/17, sample time, MCU values");
    set_raw(0, 1100); set_raw(1, 0xFFFFFF00u + 1000000u); set_raw(2, 0x10); set_raw(5, 550); set_raw(6, 505000); set_raw(22, 1000 + 31250000u);
    snap_us = 2000000; telemetry_poll_1s();
    CHECK(!tm.discontinuity && tm.rx_bps == (1000000 + 20 * 1000) * 8 && tm.tx_bps == (500000 + 20 * 500) * 8,
          "V7 MAC rates incl. 20 B per frame (%u / %u)", (unsigned)tm.rx_bps, (unsigned)tm.tx_bps);
    CHECK(tm.c[1].total == 0xFFFFFF00ull + 1000000u && tm.c[2].total == 0xFFFFF0u + 0x20u, "V7 32-bit and 24-bit wraps extended to 64 bits");
    CHECK(tm.slow_busy_permille == 500, "V7 slow-path busy 50.0 %% (%u permille)", (unsigned)tm.slow_busy_permille);
    d = render_s(&cal);
    CHECK(num(d, "rate.rx") == 8160000 && str_is(d, "rate.q", "ok") && num(d, "fpga.busy") == 50.0 && str_is(d, "fpga.q", "ok"),
          "V7 /api/s rate and busy");
    CHECK(str_is(d, "ip", "192.168.1.60") && str_is(d, "src", "dhcp") && num(d, "disc") == 0, "V7 /api/s address");
    CHECK(num(d, "fpga.clk[0]") == 1 && num(d, "fpga.clk[1]") == 0 && num(d, "fpga.clk[2]") == 1 && num(d, "fpga.clk[3]") == 0, "V7 clock bits");
    d = render_ctr();
    CHECK(num(d, "rx_bytes") == (double)(0xFFFFFF00ull + 1000000u) && num(d, "rx_frames") == 1100 && num(d, "t") == 2000000, "V7 /api/ctr totals");
    CHECK(json_valid(d) && str_is(d, "byte_basis", "dst MAC through FCS; no preamble/SFD/IFG"), "V7 /api/ctr valid, byte basis stated");
    set_raw(0, 1105); set_raw(1, 0xFFFFFF00u + 1005000u);
    snap_us = 15000000; telemetry_poll_1s();                          /* 13 s gap */
    CHECK(tm.discontinuity && tm.rx_bps == 8160000 && tm.c[0].total == 1105, "V7 gap > 10 s: disc, rates kept, totals still extended");
    d = render_s(&cal);
    CHECK(str_is(d, "rate.q", "stale") && str_is(d, "fpga.q", "stale") && num(d, "disc") == 1, "V7 gap shown as stale");
    set_raw(0, 1115); set_raw(1, 0xFFFFFF00u + 1015000u);
    snap_us = 16000000; telemetry_poll_1s();
    CHECK(!tm.discontinuity && tm.rx_bps == (10000 + 20 * 10) * 8, "V7 rates resume from the post-gap baseline (%u)", (unsigned)tm.rx_bps);
    set_raw(0, 7); set_raw(1, 700);
    snap_us = 500000; telemetry_poll_1s();                            /* FPGA reloaded: uptime and counters restart */
    CHECK(tm.discontinuity && tm.c[0].total == 1115 + 7 && tm.c[1].total == 0xFFFFFF00ull + 1015000u + 700,
          "V7 FPGA restart: the counts since restart are added, not a wrapped difference (rx_frames %llu)",
          (unsigned long long)tm.c[0].total);
    set_raw(0, 17); set_raw(1, 1700);
    snap_us = 1500000; telemetry_poll_1s();
    CHECK(!tm.discontinuity && tm.c[0].total == 1132 && tm.rx_bps == (1000 + 20 * 10) * 8, "V7 normal polling after the restart");
}

/* MON-05 protocol counters: DHCP x6 at 0x016C, ICMP x5 at 0x072C, 24-bit, extended to 64 */
static void v7b_proto(void)
{
    const char *d; unsigned i;
    memset(ctr_raw, 0, sizeof ctr_raw); memset(dhcp, 0, sizeof dhcp); memset(icmp_raw, 0, sizeof icmp_raw);
    reset_all(); tm.now_us = 0;
    put_be(dhcp + 44, 3); put_be(dhcp + 48, 2); put_be(dhcp + 52, 2); put_be(dhcp + 56, 2); put_be(dhcp + 64, 0xFFFFFE);
    icmp_raw[0] = 0xFFFFF0; icmp_raw[1] = 0xFFFFF0; icmp_raw[4] = 9;
    snap_us = 1000000; telemetry_poll_1s();
    CHECK(tm.p[0].total == 3 && tm.p[3].total == 2 && tm.p[5].total == 0xFFFFFE && tm.p[6].total == 0xFFFFF0 && tm.p[10].total == 9,
          "V7b first poll: DHCP and ICMP totals = raw");
    put_be(dhcp + 64, 0x000003); icmp_raw[0] = 0x10; icmp_raw[1] = 0x0F;
    snap_us = 2000000; telemetry_poll_1s();
    CHECK(tm.p[5].total == 0xFFFFFEu + 5u && tm.p[6].total == 0xFFFFF0u + 0x20u && tm.p[7].total == 0xFFFFF0u + 0x1Fu,
          "V7b 24-bit wraps extended (dhcp_bad %llu, echo_rx %llu)", (unsigned long long)tm.p[5].total, (unsigned long long)tm.p[6].total);
    d = render_ctr2();
    CHECK(!c_bad && json_valid(d) && num(d, "icmp_echo_rx") == (double)(0xFFFFF0u + 0x20u) && num(d, "dhcp_discover_tx") == 3
          && num(d, "dhcp_bad_rx") == (double)(0xFFFFFEu + 5u) && num(d, "t") == 2000000, "V7b /api/ctr2 totals");
    icmp_raw[0] = 4;
    snap_us = 300000; telemetry_poll_1s();                                /* FPGA restart */
    CHECK(tm.p[6].total == 0xFFFFF0u + 0x20u + 4u, "V7b FPGA restart adds the count since restart");
    for (i = 0; i < 11; i++) tm.p[i].total = 18446744073709551615ull;     /* worst case: 20 digits each */
    d = render_ctr2();
    CHECK(!c_bad && json_valid(d), "V7b /api/ctr2 worst case fits: %u B", (unsigned)c_len);
}

static void v8_link(void)
{
    const char *d;
    reset_all();
    d = render_s(&cal);
    CHECK(str_is(d, "link.q", "ok") && num(d, "link.up") == 1 && num(d, "link.mbps") == 1000 && num(d, "link.fdx") == 1, "V8 up 1000 full");
    tm.speed = 1; tm.fdx = 0; d = render_s(&cal);
    CHECK(num(d, "link.mbps") == 100 && num(d, "link.fdx") == 0, "V8 100 half");
    tm.link = 0; d = render_s(&cal);
    CHECK(num(d, "link.up") == 0 && is_null(d, "link.mbps") && is_null(d, "link.fdx"), "V8 link down: no speed or duplex");
    tm.phy_ok = 0; tm.link = 1; d = render_s(&cal);
    CHECK(str_is(d, "link.q", "fault") && is_null(d, "link.up") && is_null(d, "link.mbps") && is_null(d, "link.fdx"),
          "V8 PHY not readable: nothing reported as known");
    schema(d, "V8 phy fault");
}

/* V12 MON-10: Flash state as scanned (never assumed), SDRAM/display not configured */
static void v12_mem(void)
{
    const char *d;
    reset_all();
    d = render_id(&cal);
    CHECK(json_valid(d) && str_is(d, "mem.jedec", "c84016") && num(d, "mem.flash_bytes") == 4194304 && str_is(d, "mem.flash_q", "ok"),
          "V12 GD25Q32: JEDEC c84016, 4 MiB derived from it");
    CHECK(num(d, "mem.rec[0]") == 3 && num(d, "mem.rec[1]") == 3 && num(d, "mem.rec[2]") == 1, "V12 valid copies per record (manifest, config, cal)");
    CHECK(num(d, "mem.slots[0][0]") == SLOT_CONFIRMED && num(d, "mem.slots[0][1]") == 182203 && num(d, "mem.slots[1][0]") == SLOT_EMPTY
          && num(d, "mem.active") == 0, "V12 FPGA slots from the stored manifest");
    CHECK(str_is(d, "mem.web", "ok") && num(d, "mem.web_len") == 21480, "V12 web image verified");
    CHECK(num(d, "mem.journal[0]") == 37 && num(d, "mem.journal[2]") == 12 && num(d, "mem.journal[3]") == 1, "V12 journal occupation and mount CRC errors");
    CHECK(num(d, "mem.err[0]") == 0 && num(d, "mem.err[3]") == 0 && !has(d, "mem.err[4]"), "V12 four Flash error counters");
    CHECK(!has(d, "mem.sdram") && has(meta(), "na.sdram") && has(meta(), "na.display") && !has(render_s(&cal), "sens.sdram"),
          "V12 SDRAM and display: fixed N/A with a reason in /api/meta, never a value");
    flash_stat.jedec = 0xFFFFFFu; flash_stat.have_manifest = 0; flash_stat.web = WEB_BAD_CRC; spiflash_err[SF_ERR_VERIFY] = 2;
    d = render_id(&cal);
    CHECK(json_valid(d) && str_is(d, "mem.jedec", "ffffff") && is_null(d, "mem.flash_bytes") && str_is(d, "mem.flash_q", "fault"),
          "V12 dead bus: capacity null and fault, not a nominal 4 MiB");
    CHECK(is_null(d, "mem.slots") && !has(d, "mem.active") && str_is(d, "mem.web", "crc") && num(d, "mem.err[3]") == 2,
          "V12 no manifest -> slots null; bad web CRC and read-back failures shown");
    flash_stat.jedec = 0xEF4018u; d = render_id(&cal);
    CHECK(num(d, "mem.flash_bytes") == 16777216 && str_is(d, "mem.flash_q", "unexpected"), "V12 another chip: its own capacity, flagged unexpected");
    CHECK(has(meta(), "mem.rec") && has(meta(), "mem.err") && has(meta(), "mem.journal") && has(meta(), "mem.slot_states"), "V12 mem fields described in /api/meta");
}

static void v9_id(void)
{
    const char *d;
    reset_all();
    d = render_id(NULL);
    CHECK(json_valid(d) && str_is(d, "mac", "02:98:a6:2a:45:df") && str_is(d, "name", "MRV308_Rebuild"), "V9 MAC");
    CHECK(str_is(d, "fpga.build", "0x5a17c0de") && num(d, "fpga.build_unix") == 1796000000.0 && str_is(d, "fpga.features", "0x00000003")
          && num(d, "fpga.le") == 8000 && num(d, "fpga.ebr") == 10 && num(d, "fpga.pll") == 2 && num(d, "fpga.reset_epoch") == 7,
          "V9 FPGA build, features, static LE/EBR/PLL, reset epoch");
    CHECK(str_is(d, "mcu.reset", "power-on") && num(d, "mcu.boot") == 41 && num(d, "mcu.clk_hz") == 48000000 && *str_of(d, "mcu.fw"),
          "V9 MCU block");
    CHECK(is_null(d, "net.ntp_cfg") && num(d, "net.phy_addr") == 2, "V9 no configured NTP server -> null");
    CHECK(num(d, "cal.version") == 0 && num(d, "cal.flags") == 0 && is_null(d, "cal.saved_utc_s") && str_is(d, "cal.note", ""),
          "V9 no calibration record");
    CHECK(str_is(meta(), "mem.rebuild_area", "0x300000-0x3fffff"), "V9 Flash area (static, in /api/meta)");
    features = 0x00030000u; static2 = 0x00000007u; rst_flags = 1u << 29; telemetry_init();
    cfg.ntp_server = 0xC0A80102u; tm.ip = 0xC0A8013Cu; tm.mask = 0xFFFFFF00u; tm.dhcp_state = 3; tm.lease = 86400; tm.addr_source = 1;
    cal.version = 7; cal.flags = 7; cal.npts = 3; cal.pa2_resid_mv = 2; cal.saved_utc_us = 1796300000123456LL;
    memcpy(cal.note, "Fluke \"87V\" #12\\op", 18);
    d = render_id(&cal);
    CHECK(json_valid(d) && is_null(d, "fpga.le") && is_null(d, "fpga.ebr") && is_null(d, "fpga.pll") && is_null(d, "fpga.img"),
          "V9 occupation not embedded, no slot header -> null, not 0");
    slot_info.valid = 1; slot_info.kind = SLOT_KIND_DIAG; slot_info.le = 11828; slot_info.ebr = 45; slot_info.pll = 2;
    d = render_id(&cal);
    CHECK(json_valid(d) && num(d, "fpga.le") == 11828 && num(d, "fpga.ebr") == 45 && num(d, "fpga.pll") == 2 && str_is(d, "fpga.img", "diag"),
          "V9 audit 07: LE/EBR/PLL from the booted slot's header when the FPGA words are 0; verdict diag");
    slot_info.kind = SLOT_KIND_RELEASE; d = render_id(&cal);
    CHECK(str_is(d, "fpga.img", "diag"), "V9 a release header without timing_accepted (made before the gate) reports diag");
    slot_info.timing = SLOT_T_ACCEPTED | SLOT_T_INTERNAL | SLOT_T_RGMII_IO; d = render_id(&cal);
    CHECK(str_is(d, "fpga.img", "rel"), "V9 timing-accepted release image: rel");
    slot_info.timing |= SLOT_T_WAIVED; d = render_id(&cal);
    CHECK(str_is(d, "fpga.img", "relw") && has(meta(), "img.relw"), "V9 release image accepted with timing waivers: relw");
    slot_info.kind = SLOT_KIND_TEST; d = render_id(&cal);
    CHECK(str_is(d, "fpga.img", "test") && has(meta(), "img.diag"), "V9 R-4 test image; img values described in /api/meta");
    memset(&slot_info, 0, sizeof slot_info);
    CHECK(str_is(d, "mcu.reset", "watchdog"), "V9 watchdog reset cause");
    CHECK(str_is(d, "net.ntp_cfg", "192.168.1.2") && str_is(d, "net.ip", "192.168.1.60") && str_is(d, "net.mask", "255.255.255.0")
          && str_is(d, "net.src", "dhcp") && num(d, "net.dhcp.state") == 3 && num(d, "net.dhcp.lease") == 86400, "V9 network block");
    CHECK(num(d, "cal.version") == 7 && num(d, "cal.flags") == 7 && num(d, "cal.saved_utc_s") == 1796300000.0 && num(d, "cal.pa2_points") == 3
          && num(d, "cal.pa2_resid_mv") == 2 && str_is(d, "cal.note", "Fluke \\\"87V\\\" #12\\\\op"), "V9 calibration record, note escaped");
    memset(cal.note, 'n', sizeof cal.note); d = render_id(&cal);
    CHECK(strlen(str_of(d, "cal.note")) == sizeof cal.note - 1, "V9 an unterminated note is cut to 23 characters");
    rst_flags = 0; telemetry_init(); d = render_id(&cal);
    CHECK(str_is(d, "mcu.reset", "unknown"), "V9 no reset flag -> unknown");
    features = 0x00031F40u; static2 = 0x0A020007u; rst_flags = (1u << 27) | (1u << 26);
}

/* MON-04: "@pico <ver> <clk_hz> <usb> <act> <ram_free> *xx" (xx = 8-bit sum before " *") */
static char hbuf[96];
static const char *hb(const char *body)
{
    unsigned s = 0; const char *p;
    for (p = body; *p; p++) s += (unsigned char)*p;
    snprintf(hbuf, sizeof hbuf, "%s *%02X", body, s & 0xFFu);
    return hbuf;
}
static void v11_pico(void)
{
    const char *d;
    reset_all();
    d = render_id(&cal);
    CHECK(json_valid(d) && str_is(d, "pico.q", "na") && !has(d, "pico.ver") && num(d, "pico.lines[0]") == 0, "V11 no Pico: na, no figures");
    CHECK(pico_line("status", ms_now) == 0 && pico_line("cal show", ms_now) == 0, "V11 other console lines are not heartbeats");
    CHECK(pico_line(hb("@pico writer-1.1 125000000 1 4711 180224"), ms_now) == 1 && pico.ok == 1 && pico.bad == 0, "V11 valid heartbeat accepted");
    ms_now += 1500;
    d = render_id(&cal);
    CHECK(str_is(d, "pico.q", "ok") && str_is(d, "pico.ver", "writer-1.1") && num(d, "pico.clk_hz") == 125000000 && num(d, "pico.usb") == 1
          && num(d, "pico.act") == 4711 && num(d, "pico.ram_free") == 180224 && num(d, "pico.age_ms") == 1500, "V11 Pico figures in /api/id");
    CHECK(!has(d, "sens.pico") && !has(render_s(&cal), "pico"), "V11 Pico figures are not in the live sensor document");
    /* rejected lines: counted, figures unchanged */
    pico_line("@pico writer-1.1 125000000 1 4712 180224 *00", ms_now);               /* wrong checksum */
    pico_line(hb("@pico writer-1.1 125000000 2 4712 180224"), ms_now);               /* usb not 0/1 */
    pico_line(hb("@pico writer-1.1 125000000 1 4712"), ms_now);                      /* field missing (cut line) */
    pico_line(hb("@pico 0123456789abcdef 1 1 1 1"), ms_now);                         /* version > 15 */
    pico_line(hb("@pico v 99999999999 1 1 1"), ms_now);                              /* clock > 32 bits */
    pico_line(hb("@pico v 1x 1 1 1"), ms_now);                                       /* not a number */
    pico_line("@pico writer-1.1 125000000 1 4712 180224 *4", ms_now);                /* checksum cut */
    pico_line("@pico", ms_now);
    CHECK(pico.bad == 7 && pico.ok == 1 && pico.activity == 4711, "V11 malformed heartbeats counted and ignored (%u bad)", (unsigned)pico.bad);
    CHECK(pico_line("@pico", ms_now) == 0, "V11 '@pico' alone is not a heartbeat prefix");
    ms_now += PICO_STALE_MS;
    d = render_id(&cal);
    CHECK(str_is(d, "pico.q", "na") && !has(d, "pico.ver") && num(d, "pico.lines[0]") == 1 && num(d, "pico.lines[1]") == 7,
          "V11 no heartbeat for 6 s: na again, line counts kept");
    pico_line(hb("@pico writer-1.1 133000000 0 5000 170000"), ms_now);
    d = render_id(&cal);
    CHECK(str_is(d, "pico.q", "ok") && num(d, "pico.usb") == 0 && num(d, "pico.clk_hz") == 133000000, "V11 Pico back: present again");
}

static void v10_meta(void)
{
    static const char *const objs[] = { "rate", "fpga_busy", "mcu_busy", "stack" };
    const char *d; unsigned i; char p[64];
    for (i = 0; i < 4; i++) {
        snprintf(p, sizeof p, "%s.u", objs[i]); CHECK(has(meta(), p), "V10 meta %s has a unit", objs[i]);
        snprintf(p, sizeof p, "%s.def", objs[i]); CHECK(has(meta(), p), "V10 meta %s has a definition", objs[i]);
    }
    reset_all(); d = render_s(&cal); schema(d, "V10 uncalibrated");
    cal_vdda(&cal); cal_pa2(&cal); cal.flags |= CAL_F_TMCU; d = render_s(&cal); schema(d, "V10 fully calibrated");
    CHECK(str_is(d, "job.state", "running"), "V10 the current job is embedded");
}

int main(void)
{
    v1_fit(); v2_vdda_nodes(); v3_vin(); v4_tmcu(); v5_faults(); v6_time(); v7_counters(); v7b_proto(); v8_link(); v9_id(); v10_meta(); v11_pico(); v12_mem();
    printf("test_telemetry: %d checks, %d failures -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
