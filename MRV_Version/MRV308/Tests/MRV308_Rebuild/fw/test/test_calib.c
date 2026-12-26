/* MRV308_Rebuild - host unit tests for fw/calib.c (service-console calibration, test M-3,
 * MON-06/07/09). STATUS: written offline 2026-12-04, not compiled, not run. Plain C99:
 *   gcc -std=c99 -Wall -Wextra -O1 -I.. test_calib.c ../calib.c -o test_calib -lm
 *
 * calib.c runs unchanged; its environment is stubbed: adc_sample() answers from a physical
 * model of the board (true VDDA, VREFINT, board input voltage through a divider with an
 * offset, GD32 temperature sensor with a part-to-part error), uart_puts() captures the
 * console, cal_save() records what would go to Flash, sntp_status() gives wall time.
 *
 *  C1  command routing and argument parsing   C2  cal vdda: VREFINT within 1 mV, range checks
 *  C3  two-point PA2 fit: K and b recovered, residuals <= 1 mV, independent check <= 3 mV
 *  C4  the fit is ratiometric: a VDDA change or a later cal vdda leaves Vin unchanged
 *  C5  fit preconditions: 1 point, span < 300 mV, 5th point, degenerate, implausible divider
 *  C6  temperature: typical formula = 25 C + (1.44 V - V16) / 4.08 mV/K in centi-degrees,
 *      cal tmcu removes the part offset, range checks
 *  C7  cal save: version, boot, UTC only when valid, failure leaves the version
 *  C8  cal clear and cal note                 C9  ADC fault and PA2 saturation
 *  C10 every console line is "cal: <what> key=value ...\r\n" */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include "calib.h"
#include "hal.h"
#include "jobs.h"
#include "telemetry.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* --------------------------------------------------------------------- board model */
static double vdda = 3298.0;           /* mV, true */
static double vref = 1212.0;           /* mV, true VREFINT (nominal 1200) */
static double vin = 5000.0;            /* mV at the board input */
static double div_k = 4.92, div_b = 30.0;  /* V(PA2) = (Vin - b) / k */
static double t_true = 25.0, t_err = 0.0;  /* degC; sensor reads as if t_true + t_err */
static int adc_fault_ch = -1, noise = 2;
static unsigned call_no[32];

static double raw_of(unsigned ch)
{
    double mv;
    switch (ch) {
    case 17: mv = vref; break;
    case 2:  mv = (vin - div_b) / div_k; break;
    case 16: mv = 1440.0 - (t_true + t_err - 25.0) * 4.08; break;
    case 8:  mv = 400.0; break;
    default: mv = 1000.0;
    }
    { double r = 4095.0 * mv / vdda; return r > 4095.0 ? 4095.0 : r; }
}
int adc_sample(unsigned ch, unsigned n, uint16_t *mean, uint16_t *mn, uint16_t *mx)
{
    double r = raw_of(ch); unsigned i = call_no[ch & 31]++ % 16;
    long m = (long)floor((i + 1) * r + 0.5) - (long)floor(i * r + 0.5);   /* 16 calls sum to round(16 r) */
    (void)n;
    if ((int)ch == adc_fault_ch) return -2;
    *mean = (uint16_t)m; *mn = (uint16_t)(m - noise); *mx = (uint16_t)(m + noise);
    return 0;
}
static char out[8192]; static size_t outn;
void uart_puts(const char *s) { size_t k = strlen(s); if (outn + k < sizeof out) { memcpy(out + outn, s, k); outn += k; out[outn] = 0; } }
void hal_wdt_kick(void) { }
uint32_t jobs_boot_id(void) { return 41; }
uint64_t board_us(void) { return 123456789ull; }
static sntp_state_t ntp_state = SNTP_SYNCED; static int64_t ntp_utc = 1796300000123456LL;
sntp_state_t sntp_status(const sntp_t *s, uint64_t now, int64_t *utc, uint32_t *unc)
{ (void)s; (void)now; *utc = ntp_state == SNTP_UNSYNCED ? 0 : ntp_utc; *unc = 1000; return ntp_state; }
static int save_fail, saves; static cal_t saved;
int cal_save(cal_t *c) { saves++; if (save_fail) return -1; saved = *c; return 0; }

/* --------------------------------------------------------------------- console helpers */
static cal_t cal; static sntp_t ntp;
static int run(const char *line) { outn = 0; out[0] = 0; memset(call_no, 0, sizeof call_no); return calib_command(line, &cal, &ntp); }
/* value of key in the first output line "cal: <what> ..." ; returns 0 if found */
static int val(const char *what, const char *key, double *v)
{
    char pat[64], kp[48]; const char *l, *e, *k;
    snprintf(pat, sizeof pat, "cal: %s", what); snprintf(kp, sizeof kp, " %s=", key);
    for (l = out; (l = strstr(l, pat)) != NULL; l++) {
        if (l[strlen(pat)] != ' ' && l[strlen(pat)] != '\r') continue;
        e = strstr(l, "\r\n"); k = strstr(l, kp);
        if (k && (!e || k < e)) { *v = atof(k + strlen(kp)); return 0; }
    }
    return -1;
}
static int has(const char *s) { return strstr(out, s) != NULL; }
static void reset_cal(void) { memset(&cal, 0, sizeof cal); run("cal pa2 reset"); vdda = 3298; vref = 1212; vin = 5000; t_true = 25; t_err = 0; adc_fault_ch = -1; }

/* ===================================================================== tests */
static void c1_routing(void)
{
    reset_cal();
    CHECK(run("status") == 0 && run("calx") == 0 && run("calibrate") == 0, "C1 other console lines are not cal commands");
    CHECK(run("cal") == 1 && has("cal: record") && has("cal: live"), "C1 'cal' shows the record and live readings");
    CHECK(run("cal bogus") == 1 && has("cal: error reason=usage_"), "C1 unknown subcommand -> usage error");
    CHECK(run("cal vdda abc") == 1 && has("reason=usage_cal_vdda"), "C1 non-numeric argument refused");
    CHECK(run("cal vdda 3300x") == 1 && has("reason=usage_cal_vdda"), "C1 trailing garbage refused");
    CHECK(run("cal vdda 12345678") == 1 && has("reason=usage_cal_vdda"), "C1 more than 7 digits refused");
    CHECK(run("cal pa2 ") == 1 && has("reason=usage_cal_pa2"), "C1 missing number refused");
    CHECK(cal.flags == 0, "C1 nothing changed by refused commands");
}

static void c2_vdda(void)
{
    double v;
    reset_cal();
    CHECK(run("cal vdda 3298") && val("vdda", "vrefint_mv", &v) == 0 && fabs(v - 1212) <= 1, "C2 VREFINT from the VDDA reading: %.0f mV (true 1212)", v);
    CHECK((cal.flags & CAL_F_VDDA) && cal.vdda_meter_mv == 3298 && calib_vref_mv(&cal) == cal.vrefint_mv, "C2 stored and used");
    CHECK(run("cal vdda 2400") && has("reason=vdda_out_of_range"), "C2 VDDA reading outside 2.5..3.6 V refused");
    CHECK(run("cal vdda 3600") && has("reason=implied_vrefint_outside"), "C2 a reading taken at the wrong point (implied VREFINT 1323 mV) refused");
    CHECK(cal.vdda_meter_mv == 3298, "C2 the refused readings changed nothing");
    memset(&cal, 0, sizeof cal);
    CHECK(calib_vref_mv(&cal) == 1200 && calib_vref_mv(NULL) == 1200, "C2 without calibration the nominal 1200 mV is used");
}

/* a two-point fit at 4.5 V and 5.2 V, as test M-3 does it */
static void fit_two(void)
{
    char l[32];
    vin = 4500; snprintf(l, sizeof l, "cal pa2 %d", 4500); run(l);
    vin = 5200; snprintf(l, sizeof l, "cal pa2 %d", 5200); run(l);
    run("cal pa2 fit");
}

static void c3_fit(void)
{
    double k, b, r; int32_t worst = 0; int mv;
    reset_cal();
    fit_two();
    CHECK(val("pa2_fit", "k_mv_per_ratio", &k) == 0 && fabs(k - 4.92 * 1212) / (4.92 * 1212) < 0.002, "C3 K = %.1f mV per ratio (true %.1f)", k, 4.92 * 1212);
    CHECK(val("pa2_fit", "b_mv", &b) == 0 && fabs(b - 30) <= 4, "C3 b = %.0f mV (true 30)", b);
    CHECK(val("pa2_fit", "max_residual_mv", &r) == 0 && r <= 1, "C3 residual %.0f mV", r);
    CHECK((cal.flags & CAL_F_PA2) && cal.npts == 2 && cal.pts[0].meter_mv == 4500 && cal.pts[1].meter_mv == 5200 && cal.pts[2].meter_mv == 0, "C3 points stored for traceability");
    vin = 4900;
    CHECK(run("cal check 4900") && val("check", "error_mv", &r) == 0 && fabs(r) <= 3, "C3 independent check point error %.0f mV", r);
    for (mv = 4000; mv <= 6000; mv += 50) {                        /* the whole plausible supply range */
        uint32_t x; vin = mv;
        x = (uint32_t)((((uint64_t)(uint32_t)floor(16 * raw_of(2) + 0.5)) << 16) / (uint32_t)floor(16 * raw_of(17) + 0.5));
        if (abs(calib_vin_mv(&cal, x) - mv) > abs(worst)) worst = calib_vin_mv(&cal, x) - mv;
    }
    CHECK(abs(worst) <= 3, "C3 4.0..6.0 V reproduced within 3 mV (worst %d)", worst);
}

static void c4_ratiometric(void)
{
    double a, b;
    reset_cal(); fit_two();
    vin = 5000; run("cal check 5000"); val("check", "board_mv", &a);
    vdda = 3200;                                    /* the 3.3 V rail moves */
    run("cal check 5000"); val("check", "board_mv", &b);
    CHECK(fabs(a - b) <= 2, "C4 Vin %.0f -> %.0f mV when VDDA changes: ratiometric", a, b);
    run("cal vdda 3200");                           /* a VDDA calibration after the fit */
    run("cal check 5000"); val("check", "board_mv", &b);
    CHECK(fabs(a - b) <= 2, "C4 a later cal vdda does not disturb the PA2 fit (%.0f vs %.0f)", a, b);
}

static void c5_fit_preconditions(void)
{
    reset_cal();
    vin = 4500; run("cal pa2 4500");
    CHECK(run("cal pa2 fit") && has("reason=need_two_points"), "C5 one point refused");
    vin = 4700; run("cal pa2 4700");
    CHECK(run("cal pa2 fit") && has("reason=points_must_span_300_mV"), "C5 points closer than 300 mV refused");
    run("cal pa2 reset");
    vin = 4500; run("cal pa2 4500"); run("cal pa2 5500");          /* second reading typed, supply not moved */
    CHECK(run("cal pa2 fit") && has("reason=degenerate_points"), "C5 two readings at the same ADC value refused");
    run("cal pa2 reset");
    vin = 4500; run("cal pa2 5200"); vin = 5200; run("cal pa2 4500");   /* readings swapped */
    CHECK(run("cal pa2 fit") && has("cal: fit_rejected") && has("reason=implausible_divider"), "C5 a negative slope is rejected as implausible");
    CHECK(!(cal.flags & CAL_F_PA2), "C5 no fit stored by refused attempts");
    run("cal pa2 reset");
    vin = 4000; run("cal pa2 4000"); vin = 4400; run("cal pa2 4400"); vin = 4800; run("cal pa2 4800"); vin = 5200; run("cal pa2 5200");
    CHECK(run("cal pa2 5600") && has("reason=four_points_already"), "C5 a fifth point refused");
    CHECK(run("cal pa2 fit") && has("cal: pa2_fit") && cal.npts == 4, "C5 four points fit by least squares");
    CHECK(run("cal pa2 999") && has("reason=meter_out_of_range"), "C5 a reading under 1 V refused");
}

static void c6_temperature(void)
{
    double off; int32_t t;
    reset_cal();
    /* typical formula, no calibration: V16 = 1440 - 4.08 mV/K * (T - 25) */
    t_true = 35.0; t_err = 0;
    t = calib_tmcu_cdeg(&cal, (int32_t)floor(1440.0 - 4.08 * 10.0 + 0.5));
    CHECK(abs(t - 3500) <= 15, "C6 typical formula: 35.00 C expected, %d cdeg", t);
    t = calib_tmcu_cdeg(&cal, 1440);
    CHECK(t == 2500, "C6 1.440 V is 25.00 C (%d)", t);
    /* a part that reads 3 K high: cal tmcu at a known 31.0 C removes it. VDDA is calibrated
     * first, as in M-3: with the nominal 1200 mV the 1 % VREFINT error alone shifts V16 by
     * ~14 mV (3.4 K), which the temperature offset would then absorb as well. */
    run("cal vdda 3298");
    t_true = 31.0; t_err = 3.0;
    CHECK(run("cal tmcu 3100") && val("tmcu", "offset_c", &off) == 0 && fabs(off + 3.0) <= 0.5, "C6 offset %.2f K (expected -3.00)", off);
    CHECK((cal.flags & CAL_F_TMCU) && cal.tmcu_ref_cdeg == 3100, "C6 stored with its reference");
    t_true = 45.0;
    {
        double v16 = 1440.0 - (t_true + t_err - 25.0) * 4.08, vr = calib_vref_mv(&cal);
        uint32_t s16 = (uint32_t)floor(16 * 4095.0 * v16 / vdda + 0.5), s17 = (uint32_t)floor(16 * raw_of(17) + 0.5);
        t = calib_tmcu_cdeg(&cal, (int32_t)(vr * s16 / s17));
    }
    CHECK(abs(t - 4500) <= 40, "C6 after calibration 45 C reads %d cdeg (offset holds across temperature)", t);
    CHECK(run("cal tmcu 13000") && has("reason=reference_out_of_range"), "C6 reference above 125 C refused");
    t_true = 31.0; t_err = 40.0;
    CHECK(run("cal tmcu 3100") && has("reason=offset_over_30_C"), "C6 an offset over 30 K refused");
}

static void c7_save(void)
{
    double v;
    reset_cal(); fit_two(); saves = 0;
    cal.version = 4; ntp_state = SNTP_SYNCED;
    CHECK(run("cal save") && val("saved", "version", &v) == 0 && v == 5 && saves == 1, "C7 version 4 -> 5, one Flash write");
    CHECK(saved.version == 5 && saved.saved_boot == 41 && saved.saved_utc_us == ntp_utc && (saved.flags & CAL_F_PA2), "C7 the written record carries version, boot, UTC and the fit");
    run("cal"); CHECK(val("record", "unsaved", &v) == 0 && v == 0, "C7 nothing unsaved after a save");
    ntp_state = SNTP_UNSYNCED;
    CHECK(run("cal save") && saved.saved_utc_us == 0 && val("saved", "utc_valid", &v) == 0 && v == 0, "C7 without wall time the save time is stored as invalid");
    ntp_state = SNTP_DENIED;
    CHECK(run("cal save") && saved.saved_utc_us == ntp_utc, "C7 KoD-denied server with a held time: the holdover time is used");
    save_fail = 1;
    v = cal.version;
    CHECK(run("cal save") && has("reason=flash_write_failed") && cal.version == v, "C7 a failed write leaves the version unchanged");
    save_fail = 0; ntp_state = SNTP_SYNCED;
}

static void c8_clear_note(void)
{
    reset_cal(); fit_two(); run("cal vdda 3298"); cal.version = 7;
    CHECK(run("cal note UT61E SN1234567890ABCDEFGHIJ") && strlen(cal.note) == 23 && !strncmp(cal.note, "UT61E SN1234567890ABCDE", 23), "C8 note truncated to 23 characters");
    vin = 4500; run("cal pa2 4500");
    CHECK(run("cal clear") && cal.flags == 0 && cal.npts == 0 && cal.pa2_k_q16 == 0 && cal.vrefint_mv == 0 && cal.note[0] == 0 && cal.version == 7,
          "C8 clear forgets every value but keeps the version");
    CHECK(calib_vref_mv(&cal) == 1200, "C8 back to the nominal VREFINT");
    CHECK(run("cal pa2 fit") && has("reason=need_two_points"), "C8 pending points dropped too");
    CHECK(run("cal check 5000") && has("reason=no_pa2_calibration"), "C8 no board-input value without a fit");
}

static void c9_faults(void)
{
    reset_cal();
    adc_fault_ch = 17;
    CHECK(run("cal vdda 3298") && has("reason=adc"), "C9 VREFINT conversion fault reported");
    CHECK(run("cal pa2 4500") && has("reason=adc"), "C9 ... also for a PA2 point");
    CHECK(run("cal") && has("reason=adc"), "C9 ... and in show");
    adc_fault_ch = 2;
    CHECK(run("cal pa2 4500") && has("reason=adc"), "C9 PA2 conversion fault reported");
    adc_fault_ch = -1;
    vin = 30000;                                    /* far above the divider's range: PA2 at full scale */
    CHECK(run("cal pa2 29000") && has("reason=pa2_saturated"), "C9 a saturated PA2 reading is refused");
    CHECK(cal.flags == 0, "C9 faults store nothing");
}

static void c10_format(void)
{
    const char *l; int ok = 1;
    reset_cal(); fit_two(); run("cal");
    for (l = out; *l; ) {
        const char *e = strstr(l, "\r\n");
        if (strncmp(l, "cal: ", 5) || !e) { ok = 0; break; }
        l = e + 2;
    }
    CHECK(ok && outn > 0, "C10 every console line is 'cal: ...' and ends with CR LF");
}

int main(void)
{
    c1_routing(); c2_vdda(); c3_fit(); c4_ratiometric(); c5_fit_preconditions(); c6_temperature();
    c7_save(); c8_clear_note(); c9_faults(); c10_format();
    printf("test_calib: %d checks, %d failures -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
