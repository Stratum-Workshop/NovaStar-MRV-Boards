/* MRV308_Rebuild - analog calibration commands on the USART0 service console.
 * STATUS: written offline 2026-12-03, not compiled, not run.
 *
 * Why the console and not HTTP: a calibration changes what the board reports as measured
 * values. It is done with a meter on the bench, so it needs physical access (J6 USART0,
 * 115200 8N1), not anyone on the LAN.
 *
 * Commands (one per line; every answer line starts with "cal:" and is key=value, so
 * host/cal_session.py can record it as evidence for test M-3):
 *   cal | cal show          current record, pending points, live readings
 *   cal vdda <mV>           meter reading of VDDA -> VREFINT = mV * raw17 / 4095
 *   cal pa2 <mV>            add a meter reading of the board input (J6(10) / supply), max 4
 *   cal pa2 fit             least-squares fit over the points (>= 2, span >= 300 mV)
 *   cal pa2 reset           drop pending points
 *   cal check <mV>          compare the stored fit with a meter reading (no change)
 *   cal tmcu <cdeg>         reference temperature in centi-degC -> sensor offset
 *   cal note <text>         meter / operator note (<= 23 chars), stored with the record
 *   cal clear               forget everything in RAM (telemetry back to est/uncal/na)
 *   cal save                write the record to external Flash (version + 1, UTC, boot ID)
 * Nothing reaches Flash before "cal save"; the record lives in the calibration partition
 * (0x304000/0x305000, ping-pong, docs/02 §2), which nothing else writes.
 *
 * PA2 model: Vin = K * (raw PA2 / raw VREFINT) + b. Both conversions use the same
 * reference, so the ratio cancels VREFINT and the fit holds whatever vdda calibration is
 * applied later. Each point averages 16 x 64 conversions of each channel (1/16 LSB). */
#include "calib.h"
#include "hal.h"
#include "jobs.h"
#include "telemetry.h"                                    /* board_us() */
#include <string.h>

static struct { uint32_t x_q16; uint16_t meter_mv, spread; } pend[4];
static uint8_t npend, dirty;

/* ------------------------------------------------------------------ output helpers */
static void put(const char *s) { uart_puts(s); }
static void put_u(uint64_t v)
{
    char t[21]; int i = 20; t[i] = 0;
    do { t[--i] = (char)('0' + (v % 10u)); v /= 10u; } while (v);
    uart_puts(&t[i]);
}
static void put_i(int64_t v) { if (v < 0) { put("-"); put_u((uint64_t)(-v)); } else put_u((uint64_t)v); }
static void put_fix(int64_t v, unsigned dec)              /* v in units of 10^-dec */
{
    uint64_t p = 1, a; unsigned i;
    for (i = 0; i < dec; i++) p *= 10u;
    if (v < 0) { put("-"); a = (uint64_t)(-v); } else a = (uint64_t)v;
    put_u(a / p);
    if (dec) {
        char t[12]; uint64_t f = a % p;
        put(".");
        for (i = dec; i > 0; i--) { t[i - 1] = (char)('0' + f % 10u); f /= 10u; }
        t[dec] = 0; put(t);
    }
}
static void kv(const char *k, int64_t v) { put(" "); put(k); put("="); put_i(v); }
static void kvf(const char *k, int64_t v, unsigned dec) { put(" "); put(k); put("="); put_fix(v, dec); }
static void line(const char *what) { put("cal: "); put(what); }
static void eol(void) { put("\r\n"); }
static void fail(const char *why) { line("error"); put(" reason="); put(why); eol(); }

static int parse_int(const char *s, int32_t *v)
{
    int neg = 0; int32_t x = 0; int digits = 0;
    while (*s == ' ') s++;
    if (*s == '-') { neg = 1; s++; } else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9') { x = x * 10 + (*s++ - '0'); if (++digits > 7) return -1; }
    while (*s == ' ') s++;
    if (!digits || *s) return -1;
    *v = neg ? -x : x;
    return 0;
}

/* ------------------------------------------------------------------ conversions */
uint32_t calib_vref_mv(const cal_t *c) { return (c && (c->flags & CAL_F_VDDA) && c->vrefint_mv) ? c->vrefint_mv : 1200u; }

int32_t calib_vin_mv(const cal_t *c, uint32_t x_q16)
{
    return (int32_t)(((uint64_t)x_q16 * c->pa2_k_q16) >> 32) + c->pa2_off_mv;
}

/* GD32F3x0 typical sensor: 1.44 V at 25 C, -4.08 mV/K. In centi-degrees:
 * T = 2500 + (1440 - V16) / 4.08 * 100 = 2500 + (1440 - V16) * 10000 / 408.
 * (An earlier version used * 1000 / 408 - tenths of a degree added to hundredths - which
 * showed every deviation from 25 C ten times too small; fw/test/test_calib.c C6.) */
static int32_t typical_cdeg(int32_t v16_mv) { return 2500 + (1440 - v16_mv) * 10000 / 408; }

int32_t calib_tmcu_cdeg(const cal_t *c, int32_t v16_mv)
{
    int32_t t = typical_cdeg(v16_mv);
    return (c && (c->flags & CAL_F_TMCU)) ? t + c->tmcu_offset_cdeg : t;
}

/* 16 x 64 conversions: sum of 16 rounded means = mean in 1/16 LSB; spread = max - min */
static int avg16(unsigned ch, uint32_t *sum16, uint16_t *spread)
{
    uint16_t m, lo, hi, mn = 4095, mx = 0; uint32_t s = 0; unsigned i;
    for (i = 0; i < 16; i++) {
        if (adc_sample(ch, 64, &m, &lo, &hi)) return -1;
        s += m; if (lo < mn) mn = lo; if (hi > mx) mx = hi;
        hal_wdt_kick();
    }
    *sum16 = s; *spread = (uint16_t)(mx - mn);
    return 0;
}

/* PA2/VREFINT ratio in Q16, measured as close together as the ADC allows */
static int measure_x(uint32_t *x_q16, uint32_t *s2, uint32_t *s17, uint16_t *spread)
{
    uint16_t sp17;
    if (avg16(17, s17, &sp17) || avg16(2, s2, spread) || *s17 == 0) return -1;
    *x_q16 = (uint32_t)(((uint64_t)*s2 << 16) / *s17);
    return 0;
}

/* ------------------------------------------------------------------ commands */
static void show(const cal_t *c)
{
    uint32_t x, s2, s17, s16; uint16_t sp, sp16; unsigned i;
    line("record");
    kv("version", c->version); kv("flags", c->flags); kv("unsaved", dirty);
    kv("vrefint_mv", calib_vref_mv(c)); kv("vdda_meter_mv", c->vdda_meter_mv);
    kv("pa2_k_q16", c->pa2_k_q16); kv("pa2_off_mv", c->pa2_off_mv); kv("pa2_resid_mv", c->pa2_resid_mv);
    kv("npts", c->npts); kv("tmcu_offset_cdeg", c->tmcu_offset_cdeg); kv("tmcu_ref_cdeg", c->tmcu_ref_cdeg);
    kv("saved_utc_s", c->saved_utc_us / 1000000); kv("saved_boot", c->saved_boot);
    put(" note="); put(c->note[0] ? c->note : "-"); eol();
    for (i = 0; i < c->npts && i < 4; i++) { line("stored_point"); kv("i", i); kv("x_q16", c->pts[i].x_q16); kv("meter_mv", c->pts[i].meter_mv); eol(); }
    for (i = 0; i < npend; i++) { line("pending_point"); kv("i", i); kv("x_q16", pend[i].x_q16); kv("meter_mv", pend[i].meter_mv); eol(); }
    if (measure_x(&x, &s2, &s17, &sp) == 0 && avg16(16, &s16, &sp16) == 0) {
        uint32_t vref = calib_vref_mv(c);
        line("live");
        kvf("raw17", s17 * 100u / 16u, 2); kvf("raw2", s2 * 100u / 16u, 2);
        kv("vdda_mv", (int64_t)vref * 4095 * 16 / s17);
        kv("pa2_node_mv", (int64_t)vref * s2 / s17); kv("x_q16", x);
        if (c->flags & CAL_F_PA2) kv("vin_mv", calib_vin_mv(c, x));
        kvf("tmcu_c", calib_tmcu_cdeg(c, (int32_t)((int64_t)vref * s16 / s17)), 2);
        kv("spread_lsb", sp); eol();
    } else fail("adc");
}

static void cmd_vdda(cal_t *c, int32_t mv)
{
    uint32_t s17; uint16_t sp; uint32_t vref;
    if (mv < 2500 || mv > 3600) { fail("vdda_out_of_range_2500_3600_mV"); return; }
    if (avg16(17, &s17, &sp) || !s17) { fail("adc"); return; }
    vref = (uint32_t)((uint64_t)mv * s17 / (4095u * 16u));
    if (vref < 1140 || vref > 1260) { fail("implied_vrefint_outside_1140_1260_mV_check_the_meter_point"); return; }
    c->vrefint_mv = (uint16_t)vref; c->vdda_meter_mv = (uint16_t)mv; c->flags |= CAL_F_VDDA; dirty = 1;
    line("vdda"); kv("meter_mv", mv); kvf("raw17", s17 * 100u / 16u, 2); kv("vrefint_mv", vref); kv("spread_lsb", sp); eol();
}

static void cmd_pa2_point(int32_t mv)
{
    uint32_t x, s2, s17; uint16_t sp;
    if (mv < 1000 || mv > 30000) { fail("meter_out_of_range_1000_30000_mV"); return; }
    if (npend >= 4) { fail("four_points_already_use_cal_pa2_fit_or_reset"); return; }
    if (measure_x(&x, &s2, &s17, &sp)) { fail("adc"); return; }
    if (s2 >= 4090u * 16u) { fail("pa2_saturated"); return; }
    pend[npend].x_q16 = x; pend[npend].meter_mv = (uint16_t)mv; pend[npend].spread = sp; npend++;
    line("pa2_point"); kv("i", npend - 1); kv("meter_mv", mv); kv("x_q16", x);
    kvf("raw2", s2 * 100u / 16u, 2); kvf("raw17", s17 * 100u / 16u, 2); kv("spread_lsb", sp); eol();
}

static void cmd_pa2_fit(cal_t *c)
{
    double sx = 0, sy = 0, sxx = 0, sxy = 0, k, b, n = npend;
    int32_t ymin = 100000, ymax = -1; unsigned i; uint32_t resid = 0;
    if (npend < 2) { fail("need_two_points"); return; }
    for (i = 0; i < npend; i++) {
        double x = pend[i].x_q16 / 65536.0, y = pend[i].meter_mv;
        sx += x; sy += y; sxx += x * x; sxy += x * y;
        if (pend[i].meter_mv < ymin) ymin = pend[i].meter_mv;
        if (pend[i].meter_mv > ymax) ymax = pend[i].meter_mv;
    }
    if (ymax - ymin < 300) { fail("points_must_span_300_mV"); return; }
    if (n * sxx - sx * sx <= 0) { fail("degenerate_points"); return; }
    k = (n * sxy - sx * sy) / (n * sxx - sx * sx);             /* mV per unit ratio */
    b = (sy - k * sx) / n;
    if (k < 1000.0 || k > 20000.0 || b < -1000.0 || b > 1000.0) {
        line("fit_rejected"); kv("k_mv_per_ratio", (int64_t)k); kv("b_mv", (int64_t)b); eol();
        fail("implausible_divider_check_wiring_and_points");
        return;
    }
    c->pa2_k_q16 = (uint32_t)(k * 65536.0 + 0.5);
    c->pa2_off_mv = (int16_t)(b < 0 ? b - 0.5 : b + 0.5);
    for (i = 0; i < npend; i++) {
        int32_t e = calib_vin_mv(c, pend[i].x_q16) - pend[i].meter_mv;
        uint32_t ae = (uint32_t)(e < 0 ? -e : e);
        if (ae > resid) resid = ae;
        c->pts[i].x_q16 = pend[i].x_q16; c->pts[i].meter_mv = pend[i].meter_mv; c->pts[i].spread_lsb = pend[i].spread;
        line("fit_point"); kv("i", i); kv("meter_mv", pend[i].meter_mv); kv("fit_mv", calib_vin_mv(c, pend[i].x_q16)); kv("residual_mv", e); eol();
    }
    c->npts = npend; c->pa2_resid_mv = (uint16_t)resid; c->flags |= CAL_F_PA2; dirty = 1;
    for (i = npend; i < 4; i++) memset(&c->pts[i], 0, sizeof c->pts[i]);
    npend = 0;
    line("pa2_fit"); kvf("k_mv_per_ratio", (int64_t)(k * 100.0), 2); kv("b_mv", c->pa2_off_mv);
    kv("pa2_k_q16", c->pa2_k_q16); kv("max_residual_mv", resid); kv("points", c->npts); eol();
}

static void cmd_check(const cal_t *c, int32_t mv)
{
    uint32_t x, s2, s17; uint16_t sp; int32_t v;
    if (!(c->flags & CAL_F_PA2)) { fail("no_pa2_calibration"); return; }
    if (measure_x(&x, &s2, &s17, &sp)) { fail("adc"); return; }
    v = calib_vin_mv(c, x);
    line("check"); kv("meter_mv", mv); kv("board_mv", v); kv("error_mv", v - mv);
    kvf("error_pct", (int64_t)(v - mv) * 10000 / (mv ? mv : 1), 2); kv("x_q16", x); kv("spread_lsb", sp); eol();
}

static void cmd_tmcu(cal_t *c, int32_t ref)
{
    uint32_t s16, s17; uint16_t sp, sp17; int32_t mv, t;
    if (ref < -4000 || ref > 12500) { fail("reference_out_of_range_-40_125_C_in_cdeg"); return; }
    if (avg16(17, &s17, &sp17) || avg16(16, &s16, &sp) || !s17) { fail("adc"); return; }
    mv = (int32_t)((int64_t)calib_vref_mv(c) * s16 / s17);
    t = typical_cdeg(mv);
    if (ref - t > 3000 || ref - t < -3000) { fail("offset_over_30_C_check_the_reference"); return; }
    c->tmcu_offset_cdeg = (int16_t)(ref - t); c->tmcu_ref_cdeg = (int16_t)ref; c->flags |= CAL_F_TMCU; dirty = 1;
    line("tmcu"); kvf("reference_c", ref, 2); kvf("typical_formula_c", t, 2); kvf("offset_c", c->tmcu_offset_cdeg, 2); kv("v16_mv", mv); eol();
}

static void cmd_save(cal_t *c, const sntp_t *ntp)
{
    int64_t utc = 0; uint32_t unc; sntp_state_t st; int r;
    st = sntp_status(ntp, board_us(), &utc, &unc);
    c->saved_utc_us = (st == SNTP_SYNCED || st == SNTP_HOLDOVER || (st == SNTP_DENIED && utc != 0)) ? utc : 0;
    c->saved_boot = jobs_boot_id();
    c->version++;
    r = cal_save(c);
    if (r) { c->version--; fail("flash_write_failed"); return; }
    dirty = 0;
    line("saved"); kv("version", c->version); kv("flags", c->flags); kv("utc_valid", c->saved_utc_us != 0); eol();
}

int calib_command(const char *s, cal_t *c, const sntp_t *ntp)
{
    int32_t v;
    if (strncmp(s, "cal", 3) || (s[3] && s[3] != ' ')) return 0;
    s += 3; while (*s == ' ') s++;
    if (!*s || !strcmp(s, "show")) show(c);
    else if (!strncmp(s, "vdda ", 5)) { if (parse_int(s + 5, &v)) fail("usage_cal_vdda_<mV>"); else cmd_vdda(c, v); }
    else if (!strcmp(s, "pa2 fit")) cmd_pa2_fit(c);
    else if (!strcmp(s, "pa2 reset")) { npend = 0; line("pa2_reset"); eol(); }
    else if (!strncmp(s, "pa2 ", 4)) { if (parse_int(s + 4, &v)) fail("usage_cal_pa2_<mV>"); else cmd_pa2_point(v); }
    else if (!strncmp(s, "check ", 6)) { if (parse_int(s + 6, &v)) fail("usage_cal_check_<mV>"); else cmd_check(c, v); }
    else if (!strncmp(s, "tmcu ", 5)) { if (parse_int(s + 5, &v)) fail("usage_cal_tmcu_<centi-degC>"); else cmd_tmcu(c, v); }
    else if (!strncmp(s, "note ", 5)) {
        size_t n = strlen(s + 5); if (n > sizeof c->note - 1) n = sizeof c->note - 1;
        memset(c->note, 0, sizeof c->note); memcpy(c->note, s + 5, n); dirty = 1;
        line("note"); put(" note="); put(c->note); eol();
    }
    else if (!strcmp(s, "clear")) {
        uint16_t ver = c->version;
        memset((uint8_t *)c + 8, 0, sizeof *c - 8 - 4); c->version = ver; npend = 0; dirty = 1;
        line("cleared"); put(" note=not_saved_until_cal_save"); eol();
    }
    else if (!strcmp(s, "save")) cmd_save(c, ntp);
    else fail("usage_cal_[show|vdda|pa2|pa2_fit|pa2_reset|check|tmcu|note|clear|save]");
    return 1;
}
