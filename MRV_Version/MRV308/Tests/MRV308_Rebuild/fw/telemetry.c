/* MRV308_Rebuild - telemetry. STATUS: written offline 2026-12-03, not compiled.
 *
 * Honesty rules (WEB-05, MON-06..10): every value carries units, sample time, source,
 * calibration and quality; unsupported values are null + reason, never 0.
 * Conversions follow Preliminary_Telemetry_Report.md §3 (GigaDevice nominal values):
 *   VDDA = 1.2 V * 4095 / ADC17;  V(ch) = 1.2 V * ADCch / ADC17;
 *   T_mcu = 25 + (1.44 - V16) / 0.00408   (typical formula: "uncal" until calibrated)
 * Board input voltage = V(PA2) * divider ratio, ONLY from a stored calibration (two meter
 * points, MON-06); without it the node voltage is shown and the board voltage is "na". */
#include "telemetry.h"
#include "fpga_link.h"
#include "hal.h"
#include "jobs.h"
#include "calib.h"
#include "pico.h"
#include "spiflash.h"
#include <string.h>

#ifndef FW_VERSION
#define FW_VERSION "0.0-dev"
#endif

telemetry_t tm;

/* width of each FR_COUNTERS word (top level cnt_word order) */
static const uint8_t ctr_bits[25] = {
    24, 32, 24, 24, 24, 24, 32, 24, 24, 24, 24, 24,   /* rx frames/bytes/fcs/err/fifo, tx frames/bytes, arp, ip hdr/csum, udp rx/noport */
    24, 24, 24, 24, 24, 24, 24, 24, 24, 24,           /* tcp rx/bad/noslot/ooo/tx/rst/retx/busy/spdrop/accept */
    32, 32, 24                                        /* slow busy cycles, spi {trans,abort}, ip other */
};
static const char *const ctr_name[25] = {
    "rx_frames", "rx_bytes", "rx_fcs", "rx_err", "rx_fifo_drop", "tx_frames", "tx_bytes",
    "arp_fail", "ip_bad_hdr", "ip_bad_csum", "udp_rx", "udp_noport",
    "tcp_rx", "tcp_bad", "tcp_noslot", "tcp_ooo", "tcp_tx", "tcp_rst", "tcp_retx", "tcp_busy503",
    "tcp_busy_drop", "tcp_accept", "slow_busy_cyc", "spi", "ip_other"
};

/* protocol counters kept by the FPGA firmware (MON-05), all 24-bit */
static const char *const proto_name[11] = {
    "dhcp_discover_tx", "dhcp_offer_rx", "dhcp_request_tx", "dhcp_ack_rx", "dhcp_nak_rx", "dhcp_bad_rx",
    "icmp_echo_rx", "icmp_echo_tx", "icmp_drop_busy", "icmp_drop_oversize", "icmp_drop_badsum"
};

/* one counter word into its 64-bit total: on the first sample or after an FPGA restart the raw
 * value is the count since the FPGA started; otherwise the modular delta is added */
static void ctr_add(ctr64_t *c, uint32_t raw, int fresh)
{
    uint32_t mask = (c->bits == 32) ? 0xFFFFFFFFu : 0x00FFFFFFu;
    c->total += fresh ? (raw & mask) : ((raw - c->last_raw) & mask);
    c->last_raw = raw;
}

uint64_t board_us(void) { return fpga_rd64(FR_UPTIME) & 0xFFFFFFFFFFFFull; }

void telemetry_init(void)
{
    unsigned i;
    memset(&tm, 0, sizeof tm);
    for (i = 0; i < 25; i++) tm.c[i].bits = ctr_bits[i];
    for (i = 0; i < 11; i++) tm.p[i].bits = 24;
    tm.build_id = fpga_rd32(FR_BUILD_ID); tm.build_unix = fpga_rd32(FR_BUILD_UNIX);
    tm.features = fpga_rd32(FR_FEATURES); tm.static2 = fpga_rd32(FR_STATIC2);
    tm.reset_flags = hal_reset_flags();
}

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static void adc_read(unsigned ch, adc_ch_t *a)
{
    a->err = (int8_t)adc_sample(ch, 16, &a->mean, &a->mn, &a->mx);
}

void telemetry_poll_1s(void)
{
    uint8_t b[100], d[68];
    unsigned i;
    uint64_t dt;

    int restart;

    fpga_snapshot();
    tm.prev_us = tm.now_us;
    tm.now_us = fpga_rd64(FR_SNAP_UPTIME) & 0xFFFFFFFFFFFFull;
    /* uptime going backwards = the FPGA was reloaded or reset: its counters restarted from 0 */
    restart = tm.prev_us != 0 && tm.now_us < tm.prev_us;
    dt = restart ? 0 : tm.now_us - tm.prev_us;
    tm.discontinuity = (tm.prev_us == 0) || restart || dt > 10000000ull;
    tm.clock_status = fpga_rd8(FR_CLOCK);

    /* counters: one 100-byte read, word-atomic; extend to 64 bits (MON-05) */
    fpga_read(FR_COUNTERS, b, sizeof b);
    /* first sample, or after an FPGA restart: add the value (counts since the FPGA started; a
     * modular delta against the old value would add up to 2^32 of garbage). Otherwise add the
     * modular delta. After a gap > 10 s a counter may have wrapped more than once: the delta is
     * still added, but the interval is reported with "disc":1 so the total is never silently
     * trusted. */
    for (i = 0; i < 25; i++) ctr_add(&tm.c[i], be32(&b[4 * i]), tm.prev_us == 0 || restart);
    fpga_read(FR_ICMP_CNT, d, 20);
    for (i = 0; i < 5; i++) ctr_add(&tm.p[6 + i], be32(&d[4 * i]), tm.prev_us == 0 || restart);
    /* MAC traffic rates (docs/03 §2.10): bytes + 20 per frame (preamble, SFD, IFG) */
    {
        static uint64_t prx_b, ptx_b, prx_f, ptx_f;
        if (!tm.discontinuity && dt) {
            uint64_t rb = (tm.c[1].total - prx_b) + 20u * (tm.c[0].total - prx_f);
            uint64_t tb = (tm.c[6].total - ptx_b) + 20u * (tm.c[5].total - ptx_f);
            tm.rx_bps = (uint32_t)(rb * 8u * 1000000u / dt);
            tm.tx_bps = (uint32_t)(tb * 8u * 1000000u / dt);
            tm.slow_busy_permille = (uint32_t)(((uint64_t)((be32(&b[88]) - tm.slow_busy_prev)) * 1000u) /
                                               (dt * 625u / 10u));   /* 62.5 cycles per us */
        }
        prx_b = tm.c[1].total; ptx_b = tm.c[6].total; prx_f = tm.c[0].total; ptx_f = tm.c[5].total;
        tm.slow_busy_prev = be32(&b[88]);
    }

    /* DHCP block: 0x0140 .. 0x0183, state and the six DHCP counters */
    fpga_read(FR_DHCP_STATE, d, 68);
    tm.dhcp_state = d[0]; tm.addr_source = d[1];
    tm.ip = be32(&d[4]); tm.mask = be32(&d[8]); tm.gw = be32(&d[12]); tm.dns = be32(&d[16]);
    tm.ntp = be32(&d[20]); tm.server = be32(&d[24]); tm.lease = be32(&d[28]); tm.lease_left = be32(&d[40]);
    for (i = 0; i < 6; i++) ctr_add(&tm.p[i], be32(&d[44 + 4 * i]), tm.prev_us == 0 || restart);

    /* analog (about 5 x 20 conversions) */
    adc_read(2, &tm.a_pa2); adc_read(8, &tm.a_pb0); adc_read(9, &tm.a_pb1);
    adc_read(16, &tm.a_temp); adc_read(17, &tm.a_vref);
    tm.adc_t = tm.now_us;

    tm.cpu_busy = hal_cpu_busy_pct();
    tm.stack_free = hal_stack_free_min();
}

/* /api/ctr: 64-bit canonical totals (MON-05). Byte counters: destination MAC .. FCS. */
void telemetry_render_counters(jw_t *w)
{
    unsigned i;
    jw_obj(w);
    jw_key(w, "t"); jw_u64(w, tm.now_us);
    jw_key(w, "disc"); jw_u64(w, tm.discontinuity);
    jw_key(w, "byte_basis"); jw_str(w, "dst MAC through FCS; no preamble/SFD/IFG");
    for (i = 0; i < 25; i++) { jw_key(w, ctr_name[i]); jw_u64(w, tm.c[i].total); }
    jw_end(w);
}
/* /api/ctr2: DHCP and ICMP counters kept by the FPGA firmware, as 64-bit totals (MON-05).
 * A separate document because /api/ctr is already close to the 1176-byte body limit. */
void telemetry_render_proto(jw_t *w)
{
    unsigned i;
    jw_obj(w);
    jw_key(w, "t"); jw_u64(w, tm.now_us);
    jw_key(w, "disc"); jw_u64(w, tm.discontinuity);
    for (i = 0; i < 11; i++) { jw_key(w, proto_name[i]); jw_u64(w, tm.p[i].total); }
    jw_end(w);
}
/* A conversion that failed, or an input at full scale: a clipped reading only says "at least
 * VDDA", so it is a fault, not a value (MON-09). */
static int adc_bad(const adc_ch_t *c) { return c->err || c->mx >= 4095u; }
/* millivolts of a channel against VREFINT (nominal 1200 mV unless calibrated, fw/calib.c) */
static int32_t ch_mv(const adc_ch_t *c, const cal_t *cal)
{
    if (adc_bad(&tm.a_vref) || tm.a_vref.mean == 0) return -1;
    return (int32_t)((uint32_t)c->mean * calib_vref_mv(cal) / tm.a_vref.mean);
}
static int vdda_cal(const cal_t *cal) { return cal && (cal->flags & CAL_F_VDDA); }

/* ------------------------------------------------------------------ documents
 * The HTTP body area is RESP_MAX - BODY_OFF = 1176 bytes, so the telemetry is split:
 *   /api/meta  static: units, sources, averaging, definitions, N/A reasons, code names
 *              (const in MCU Flash, streamed; api_meta.json is the source)
 *   /api/id    identity and network configuration, slow-changing  (~520 B)
 *   /api/s     live values, 1 s                                    (~1000 B worst case)
 *   /api/ctr   64-bit counters                                      (~1000 B worst case)
 * Live analog values are [value, raw, quality, calibration]; value and raw are null when
 * the quality is "fault" or "na" (MON-09: faults never become engineering values). */
const char telemetry_meta_json[] =
#include "api_meta.inc"
;
const unsigned telemetry_meta_len = sizeof telemetry_meta_json - 1;

static void sens(jw_t *w, const char *key, int ok, int64_t v, unsigned dec, int32_t raw, const char *q, const char *cal)
{
    jw_key(w, key); jw_arr(w);
    jw_sep(w); if (ok) jw_fix(w, v, dec); else jw_raw(w, "null");
    jw_sep(w); if (ok && raw >= 0) jw_i64(w, raw); else jw_raw(w, "null");
    jw_sep(w); jw_str(w, q);
    jw_sep(w); if (cal) jw_str(w, cal); else jw_raw(w, "null");
    jw_arr_end(w);
}

/* A node voltage against VREFINT: "est" until VREFINT is calibrated ('cal vdda'), because
 * the nominal 1.200 V reference carries the part's error (about 1 %) into every value. */
static void analog(jw_t *w, const char *key, const adc_ch_t *c, const cal_t *cal)
{
    int32_t mv = ch_mv(c, cal);
    const char *cs = vdda_cal(cal) ? "vref-cal" : "vref-nominal";
    if (adc_bad(c) || mv < 0) sens(w, key, 0, 0, 0, -1, "fault", cs);
    else sens(w, key, 1, mv, 3, c->mean, vdda_cal(cal) ? "ok" : "est", cs);
}

static const char *reset_cause(void)
{
    uint32_t f = tm.reset_flags;
    return (f & (1u << 29)) ? "watchdog" : (f & (1u << 28)) ? "software" :
           (f & (1u << 27)) ? "power-on" : (f & (1u << 26)) ? "pin" : "unknown";
}

void telemetry_render(jw_t *w, const cal_t *cal, const sntp_t *ntp, const config_t *cfg)
{
    int64_t utc; uint32_t unc; sntp_state_t ts;
    static const char *const tsn[] = { "unsynced", "synced", "holdover", "stale", "denied" };
    uint64_t now = tm.now_us;
    const char *rq = tm.discontinuity ? "stale" : "ok";

    jw_obj(w);
    jw_key(w, "t"); jw_u64(w, now);                     /* snapshot time of every value below */
    jw_key(w, "now"); jw_u64(w, board_us());            /* render time: sample age = now - t */
    jw_key(w, "disc"); jw_u64(w, tm.discontinuity);

    /* ---- time (TIME-02/03); utc_us refers to t */
    ts = sntp_status(ntp, now, &utc, &unc);
    jw_key(w, "time"); jw_obj(w);
    jw_key(w, "state"); jw_str(w, tsn[ts]);
    jw_key(w, "server"); jw_ip(w, ntp->server_ip);
    jw_key(w, "stratum"); jw_u64(w, ntp->stratum);
    jw_key(w, "tz_min"); jw_i64(w, cfg->tz_offset_min);
    jw_key(w, "cnt"); jw_arr(w);                        /* [good, rejected, timeouts, last_err]; names in /api/meta */
    jw_sep(w); jw_u64(w, ntp->good); jw_sep(w); jw_u64(w, ntp->bad);
    jw_sep(w); jw_u64(w, ntp->timeouts); jw_sep(w); jw_u64(w, (unsigned)ntp->last_err);
    jw_arr_end(w);
    if (ts == SNTP_SYNCED || ts == SNTP_HOLDOVER || (ts == SNTP_DENIED && utc != 0)) {   /* denied: holdover of an earlier sync */
        jw_key(w, "utc_us"); jw_i64(w, utc);
        jw_key(w, "unc_us"); jw_u64(w, unc);
        /* a sync can be newer than the 1 s snapshot t: age 0, never an unsigned wrap */
        jw_key(w, "age_s"); jw_u64(w, now > ntp->last_sync_mono_us ? (now - ntp->last_sync_mono_us) / 1000000u : 0);
        jw_key(w, "delay_us"); jw_u64(w, ntp->last_delay_us);
        jw_key(w, "step_us"); jw_i64(w, ntp->last_step_us);
    } else { jw_key(w, "utc_us"); jw_raw(w, "null"); }
    jw_end(w);

    /* ---- address and link */
    jw_key(w, "ip"); jw_ip(w, tm.ip);
    jw_key(w, "src"); jw_str(w, tm.addr_source == 1 ? "dhcp" : tm.addr_source == 2 ? "static" : "none");
    jw_key(w, "link"); jw_obj(w);
    /* PHY not readable: nothing is known (null). Link down: no speed or duplex (null). */
    jw_key(w, "q"); jw_str(w, tm.phy_ok ? "ok" : "fault");
    jw_key(w, "up"); if (tm.phy_ok) jw_u64(w, tm.link); else jw_raw(w, "null");
    jw_key(w, "mbps"); if (tm.phy_ok && tm.link) jw_u64(w, tm.speed == 2 ? 1000 : tm.speed == 1 ? 100 : 10); else jw_raw(w, "null");
    jw_key(w, "fdx"); if (tm.phy_ok && tm.link) jw_u64(w, tm.fdx); else jw_raw(w, "null");
    jw_end(w);
    jw_key(w, "rate"); jw_obj(w);                       /* MAC traffic rate, not goodput (NET-05) */
    jw_key(w, "rx"); jw_u64(w, tm.rx_bps); jw_key(w, "tx"); jw_u64(w, tm.tx_bps); jw_key(w, "q"); jw_str(w, rq);
    jw_end(w);

    /* ---- FPGA runtime activity (static occupation is in /api/id) */
    jw_key(w, "fpga"); jw_obj(w);
    jw_key(w, "clk"); jw_arr(w);                        /* CLOCK_STATUS b0..b3, names in /api/meta "clk" */
    jw_sep(w); jw_u64(w, (tm.clock_status >> 0) & 1u); jw_sep(w); jw_u64(w, (tm.clock_status >> 1) & 1u);
    jw_sep(w); jw_u64(w, (tm.clock_status >> 2) & 1u); jw_sep(w); jw_u64(w, (tm.clock_status >> 3) & 1u);
    jw_arr_end(w);
    jw_key(w, "busy"); jw_fix(w, tm.slow_busy_permille, 1); jw_key(w, "q"); jw_str(w, rq);
    jw_end(w);

    /* ---- MCU runtime */
    jw_key(w, "mcu"); jw_obj(w);
    jw_key(w, "busy"); jw_u64(w, tm.cpu_busy);
    jw_key(w, "stack"); jw_u64(w, tm.stack_free);
    jw_end(w);

    /* ---- analog (MON-06..09) */
    jw_key(w, "sens"); jw_obj(w);
    jw_key(w, "t"); jw_u64(w, tm.adc_t);
    /* VDDA = VREFINT x 4095 / raw17: the reference channel measured against VDDA (the same
     * formula as 'cal vdda' in fw/calib.c). Not ch_mv(): that would give VREFINT itself. */
    if (adc_bad(&tm.a_vref) || !tm.a_vref.mean) sens(w, "vdda", 0, 0, 0, -1, "fault", vdda_cal(cal) ? "vref-cal" : "vref-nominal");
    else sens(w, "vdda", 1, (int64_t)calib_vref_mv(cal) * 4095 / tm.a_vref.mean, 3, tm.a_vref.mean,
              vdda_cal(cal) ? "ok" : "est", vdda_cal(cal) ? "vref-cal" : "vref-nominal");
    analog(w, "pa2", &tm.a_pa2, cal);
    /* board input: ratiometric fit from "cal pa2" points (fw/calib.c); without it "na" */
    if (cal && (cal->flags & CAL_F_PA2) && cal->npts >= 2 && !adc_bad(&tm.a_pa2) && !adc_bad(&tm.a_vref) && tm.a_vref.mean) {
        uint32_t x = (uint32_t)(((uint64_t)tm.a_pa2.mean << 16) / tm.a_vref.mean);
        sens(w, "vin", 1, calib_vin_mv(cal, x), 3, tm.a_pa2.mean, "ok", "pa2-div");
    } else if (cal && (cal->flags & CAL_F_PA2)) sens(w, "vin", 0, 0, 0, -1, "fault", "pa2-div");
    else sens(w, "vin", 0, 0, 0, -1, "na", NULL);
    analog(w, "pb0", &tm.a_pb0, cal);
    analog(w, "rt1_node", &tm.a_pb1, cal);
    if (!adc_bad(&tm.a_temp) && !adc_bad(&tm.a_vref) && tm.a_vref.mean) {
        int cald = cal && (cal->flags & CAL_F_TMCU);
        sens(w, "tmcu", 1, calib_tmcu_cdeg(cal, ch_mv(&tm.a_temp, cal)), 2,
             tm.a_temp.mean, cald ? "ok" : "uncal", cald ? "tmcu-offset" : "typical-formula");
    } else sens(w, "tmcu", 0, 0, 0, -1, "fault", NULL);
    jw_end(w);

    /* ---- job (all sessions see the same id and state, WEB-06) */
    jw_key(w, "job"); jobs_render_current(w);
    jw_end(w);
}

/* /api/id: identity, static occupation and address configuration (MON-01/02/03/10) */
void telemetry_render_id(jw_t *w, const config_t *cfg, const cal_t *cal)
{
    unsigned i; static const char hx[] = "0123456789abcdef";
    jw_obj(w);
    jw_key(w, "name"); jw_str(w, "MRV308_Rebuild");
    jw_key(w, "mac"); jw_ch(w, '"');
    for (i = 0; i < 6; i++) { if (i) jw_ch(w, ':'); jw_ch(w, hx[cfg->mac[i] >> 4]); jw_ch(w, hx[cfg->mac[i] & 15]); }
    jw_ch(w, '"');

    jw_key(w, "fpga"); jw_obj(w);
    jw_key(w, "build"); jw_hex32(w, tm.build_id);
    jw_key(w, "build_unix"); jw_u64(w, tm.build_unix);
    jw_key(w, "features"); jw_hex32(w, tm.features >> 16);
    /* static occupation: the FPGA's own words if built in, else the booted slot's header
     * (make_fpga_slot.py copies them from build_record.json); 0 in both -> null */
    {
        unsigned le = tm.features & 0xFFFFu, ebr = tm.static2 >> 24, pll = (tm.static2 >> 16) & 0xFFu;
        if (slot_info.valid) { if (!le) le = slot_info.le; if (!ebr) ebr = slot_info.ebr; if (!pll) pll = slot_info.pll; }
        jw_key(w, "le"); if (le) jw_u64(w, le); else jw_raw(w, "null");
        jw_key(w, "ebr"); if (ebr) jw_u64(w, ebr); else jw_raw(w, "null");
        jw_key(w, "pll"); if (pll) jw_u64(w, pll); else jw_raw(w, "null");
    }
    jw_key(w, "reset_epoch"); jw_u64(w, tm.static2 & 0xFFFFu);
    /* timing gate of the booted image (audit 07 finding 3): rel = timing accepted, relw = accepted with board-checked waivers, diag = not */
    jw_key(w, "img");
    if (!slot_info.valid) jw_raw(w, "null");
    else jw_str(w, slot_info.kind == SLOT_KIND_TEST ? "test"
                 : (slot_info.kind == SLOT_KIND_RELEASE && (slot_info.timing & SLOT_T_ACCEPTED))
                   ? ((slot_info.timing & SLOT_T_WAIVED) ? "relw" : "rel") : "diag");
    jw_end(w);

    jw_key(w, "mcu"); jw_obj(w);
    jw_key(w, "fw"); jw_str(w, FW_VERSION);
    jw_key(w, "clk_hz"); jw_u64(w, 48000000u);
    jw_key(w, "reset"); jw_str(w, reset_cause());
    jw_key(w, "boot"); jw_u64(w, jobs_boot_id());
    jw_end(w);

    /* Pico service interface (MON-04): its own figures from its heartbeat, or "na" */
    jw_key(w, "pico"); jw_obj(w);
    {
        uint32_t now = hal_ms();
        if (pico_present(now)) {
            jw_key(w, "q"); jw_str(w, "ok");
            jw_key(w, "ver"); jw_str(w, pico.ver);
            jw_key(w, "clk_hz"); jw_u64(w, pico.clk_hz);
            jw_key(w, "usb"); jw_u64(w, pico.usb);
            jw_key(w, "act"); jw_u64(w, pico.activity);
            jw_key(w, "ram_free"); jw_u64(w, pico.ram_free);
            jw_key(w, "age_ms"); jw_u64(w, (uint32_t)(now - pico.at_ms));
        } else { jw_key(w, "q"); jw_str(w, "na"); }
        jw_key(w, "lines"); jw_arr(w); jw_sep(w); jw_u64(w, pico.ok); jw_sep(w); jw_u64(w, pico.bad); jw_arr_end(w);
    }
    jw_end(w);

    jw_key(w, "net"); jw_obj(w);
    jw_key(w, "ip"); jw_ip(w, tm.ip); jw_key(w, "mask"); jw_ip(w, tm.mask); jw_key(w, "gw"); jw_ip(w, tm.gw);
    jw_key(w, "src"); jw_str(w, tm.addr_source == 1 ? "dhcp" : tm.addr_source == 2 ? "static" : "none");
    jw_key(w, "hostname"); jw_str(w, "MRV308_Rebuild");
    jw_key(w, "dhcp"); jw_obj(w);
    jw_key(w, "state"); jw_u64(w, tm.dhcp_state); jw_key(w, "server"); jw_ip(w, tm.server);
    jw_key(w, "lease"); jw_u64(w, tm.lease); jw_key(w, "left"); jw_u64(w, tm.lease_left);
    jw_key(w, "dns"); jw_ip(w, tm.dns); jw_key(w, "ntp"); jw_ip(w, tm.ntp);
    jw_end(w);
    jw_key(w, "ntp_cfg"); if (cfg->ntp_server) jw_ip(w, cfg->ntp_server); else jw_raw(w, "null");
    jw_key(w, "phy_addr"); jw_u64(w, 2);
    jw_key(w, "phy_raw"); jw_u64(w, tm.phy_raw);
    jw_end(w);

    /* calibration record (MON-09: calibration version and provenance) */
    jw_key(w, "cal"); jw_obj(w);
    jw_key(w, "version"); jw_u64(w, cal ? cal->version : 0);
    jw_key(w, "flags"); jw_u64(w, cal ? cal->flags : 0);              /* b0 vdda, b1 pa2, b2 tmcu */
    jw_key(w, "saved_utc_s"); if (cal && cal->saved_utc_us) jw_i64(w, cal->saved_utc_us / 1000000); else jw_raw(w, "null");
    jw_key(w, "pa2_points"); jw_u64(w, cal ? cal->npts : 0);
    jw_key(w, "pa2_resid_mv"); jw_u64(w, cal ? cal->pa2_resid_mv : 0);
    jw_key(w, "note"); { char n[sizeof cal->note]; memset(n, 0, sizeof n); if (cal) memcpy(n, cal->note, sizeof n - 1); jw_str(w, n); }
    jw_end(w);

    /* MON-10: external Flash as verified at boot and after every write (store_scan) */
    jw_key(w, "mem"); jw_obj(w);
    {
        uint32_t occ[4], fb = flash_bytes_from_jedec(flash_stat.jedec);
        jw_key(w, "jedec"); jw_ch(w, '"');
        for (i = 0; i < 6; i++) jw_ch(w, hx[(flash_stat.jedec >> (20 - 4 * i)) & 15u]);
        jw_ch(w, '"');
        jw_key(w, "flash_bytes"); if (fb) jw_u64(w, fb); else jw_raw(w, "null");
        jw_key(w, "flash_q"); jw_str(w, !fb ? "fault" : flash_stat.jedec == 0xC84016u ? "ok" : "unexpected");
        jw_key(w, "rec"); jw_arr(w);
        for (i = 0; i < 3; i++) { jw_sep(w); jw_u64(w, flash_stat.rec[i]); }
        jw_arr_end(w);
        jw_key(w, "slots");
        if (flash_stat.have_manifest) {
            jw_arr(w);
            for (i = 0; i < 2; i++) { jw_sep(w); jw_arr(w); jw_sep(w); jw_u64(w, flash_stat.slot_state[i]); jw_sep(w); jw_u64(w, flash_stat.slot_len[i]); jw_arr_end(w); }
            jw_arr_end(w);
            jw_key(w, "active"); jw_u64(w, flash_stat.active);
        } else jw_raw(w, "null");
        jw_key(w, "web"); jw_str(w, flash_stat.web == WEB_OK ? "ok" : flash_stat.web == WEB_BAD_CRC ? "crc" : "none");
        jw_key(w, "web_len"); jw_u64(w, flash_stat.web_len);
        jobs_journal_occ(occ);
        jw_key(w, "journal"); jw_arr(w);
        for (i = 0; i < 4; i++) { jw_sep(w); jw_u64(w, occ[i]); }
        jw_arr_end(w);
        jw_key(w, "err"); jw_arr(w);
        for (i = 0; i < SF_ERR_N; i++) { jw_sep(w); jw_u64(w, spiflash_err[i]); }
        jw_arr_end(w);
        /* SDRAM and display: fixed "not configured in this build", /api/meta na.sdram / na.display */
    }
    jw_end(w);
    jw_end(w);
}
