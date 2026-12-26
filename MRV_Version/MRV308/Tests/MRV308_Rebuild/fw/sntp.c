/* MRV308_Rebuild - SNTP client core. STATUS: written offline, not compiled/tested. See sntp.h. */
#include "sntp.h"
#include <string.h>

static uint64_t rd64(const uint8_t *p)
{
    uint64_t v = 0; int i;
    for (i = 0; i < 8; i++) v = (v << 8) | p[i];
    return v;
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void wr64(uint8_t *p, uint64_t v)
{
    int i;
    for (i = 7; i >= 0; i--) { p[i] = (uint8_t)v; v >>= 8; }
}

/* RFC 4330 §3: if bit 0 of the seconds field is set, the time is in 1968-2036
 * (era 0); otherwise it is in 2036-2104 (era 1, seconds relative to 2036-02-07).
 * Valid for timestamps between 1968 and 2104, which covers this product. */
int64_t ntp64_to_unix_us(uint64_t ntp)
{
    uint32_t sec  = (uint32_t)(ntp >> 32);
    uint32_t frac = (uint32_t)ntp;
    int64_t  s = (int64_t)sec - NTP_UNIX_OFFSET;
    if ((sec & 0x80000000u) == 0) s += 4294967296LL;          /* era 1 */
    return s * 1000000LL + (int64_t)(((uint64_t)frac * 1000000u) >> 32);
}

uint64_t unix_us_to_ntp64(int64_t unix_us)
{
    int64_t  s  = unix_us / 1000000LL;
    int64_t  us = unix_us % 1000000LL;
    if (us < 0) { us += 1000000LL; s -= 1; }               /* floor division for times before 1970 */
    uint64_t sec = (uint64_t)(s + NTP_UNIX_OFFSET) & 0xFFFFFFFFu;   /* era wraps naturally */
    /* round the fraction UP: ntp64_to_unix_us truncates, so unix -> NTP -> unix is exact
     * (a truncating conversion here lost 1 us on most values; tests/test_sntp.c T1) */
    uint64_t frac = (((uint64_t)us << 32) + 999999u) / 1000000u;
    return (sec << 32) | frac;
}

void sntp_init(sntp_t *s, uint32_t server_ip, uint64_t now_mono_us)
{
    memset(s, 0, sizeof *s);
    s->server_ip = server_ip;
    s->interval_s = SNTP_RETRY_MIN_S;
    s->next_mono_us = now_mono_us + 1000000u;              /* first attempt 1 s after start */
    s->state = SNTP_UNSYNCED;
}

int sntp_poll(sntp_t *s, uint64_t now, uint64_t random64, uint8_t pkt[SNTP_PKT_LEN])
{
    if (s->state == SNTP_DENIED || s->server_ip == 0) return 0;
    if (s->in_flight) {
        if (now - s->t1_mono_us < (uint64_t)SNTP_TIMEOUT_MS * 1000u) return 0;
        s->in_flight = 0; s->timeouts++;
        /* failure: exponential backoff from RETRY_MIN up to the normal poll interval. An
         * interval already above it (raised by KoD RATE) is kept: a timeout must never
         * make the client poll faster than the server asked (tests/test_sntp.c T9). */
        if (s->interval_s < SNTP_RETRY_MIN_S) s->interval_s = SNTP_RETRY_MIN_S;
        else if (s->interval_s < SNTP_POLL_S)
            s->interval_s = s->interval_s * 2 > SNTP_POLL_S ? SNTP_POLL_S : s->interval_s * 2;
        s->next_mono_us = now + (uint64_t)s->interval_s * 1000000u;
        return 0;
    }
    if (now < s->next_mono_us) return 0;
    memset(pkt, 0, SNTP_PKT_LEN);
    pkt[0] = (0u << 6) | (4u << 3) | 3u;                    /* LI 0, VN 4, mode 3 (client) */
    s->nonce = random64 | 1u;                               /* never zero */
    wr64(&pkt[40], s->nonce);                               /* transmit timestamp = nonce */
    s->t1_mono_us = now;
    s->in_flight = 1;
    return 1;
}

sntp_err_t sntp_receive(sntp_t *s, const uint8_t *p, size_t n, uint32_t src_ip, uint16_t src_port,
                        uint64_t t4)
{
    sntp_err_t e = SNTP_OK;
    uint8_t li, vn, mode, stratum;
    uint64_t org, rec, xmt;
    int64_t t2, t3, d, base;
    uint32_t root_delay_us, root_disp_us;

    if (!s->in_flight) { s->bad++; s->last_err = SNTP_E_ORIGIN; return SNTP_E_ORIGIN; }   /* unsolicited: counted too (T-3) */
    if (n < SNTP_PKT_LEN)                         { e = SNTP_E_SHORT;   goto bad; }
    if (src_ip != s->server_ip || src_port != 123){ e = SNTP_E_SOURCE;  goto bad; }
    li = p[0] >> 6; vn = (p[0] >> 3) & 7; mode = p[0] & 7; stratum = p[1];
    if (mode != 4)                                { e = SNTP_E_MODE;    goto bad; }
    if (vn < 3 || vn > 4)                         { e = SNTP_E_VERSION; goto bad; }
    org = rd64(&p[24]); rec = rd64(&p[32]); xmt = rd64(&p[40]);
    if (org != s->nonce)                          { e = SNTP_E_ORIGIN;  goto bad; }   /* not our request */
    if (stratum == 0) {                                                              /* Kiss-o'-Death */
        if (memcmp(&p[12], "RATE", 4) == 0) {
            s->interval_s = s->interval_s * 2 > SNTP_POLL_MAX_S ? SNTP_POLL_MAX_S : s->interval_s * 2;
            e = SNTP_E_KOD_RATE;
        } else if (memcmp(&p[12], "DENY", 4) == 0 || memcmp(&p[12], "RSTR", 4) == 0) {
            s->state = SNTP_DENIED;
            e = SNTP_E_KOD_DENY;
        } else e = SNTP_E_STRATUM;
        goto bad;
    }
    if (stratum > 15)                             { e = SNTP_E_STRATUM;    goto bad; }
    if (li == 3)                                  { e = SNTP_E_LEAP_ALARM; goto bad; }   /* server unsynchronised */
    if (xmt == 0 || rec == 0)                     { e = SNTP_E_ZERO_TX;    goto bad; }

    t2 = ntp64_to_unix_us(rec);
    t3 = ntp64_to_unix_us(xmt);
    d  = (int64_t)(t4 - s->t1_mono_us) - (t3 - t2);          /* round-trip delay */
    if (d < 0 || d > SNTP_MAX_DELAY_US || t3 < t2) { e = SNTP_E_DELAY; goto bad; }

    /* base = utc - mono at the midpoint: ((T2 - t1) + (T3 - t4)) / 2 */
    base = ((t2 - (int64_t)s->t1_mono_us) + (t3 - (int64_t)t4)) / 2;
    root_delay_us = (uint32_t)(((uint64_t)rd32(&p[4]) * 1000000u) >> 16);
    root_disp_us  = (uint32_t)(((uint64_t)rd32(&p[8]) * 1000000u) >> 16);

    s->last_step_us = (s->state == SNTP_UNSYNCED) ? 0 : base - s->base_us;
    s->base_us = base;
    s->last_sync_mono_us = t4;
    s->last_delay_us = (uint32_t)d;
    s->base_uncert_us = (uint32_t)(d / 2) + root_delay_us / 2 + root_disp_us;
    s->stratum = stratum;
    s->state = SNTP_SYNCED;
    s->interval_s = SNTP_POLL_S;
    s->in_flight = 0;
    s->good++;
    s->last_err = SNTP_OK;
    s->next_mono_us = t4 + (uint64_t)s->interval_s * 1000000u;
    return SNTP_OK;

bad:
    /* A rejected datagram does not end the wait unless it was a valid answer to our
     * request that we refuse (KoD); spoofed/foreign datagrams are just counted. */
    s->bad++;
    s->last_err = e;
    if (e == SNTP_E_KOD_RATE || e == SNTP_E_KOD_DENY || e == SNTP_E_STRATUM ||
        e == SNTP_E_LEAP_ALARM || e == SNTP_E_DELAY || e == SNTP_E_ZERO_TX) {
        s->in_flight = 0;
        s->next_mono_us = t4 + (uint64_t)s->interval_s * 1000000u;
    }
    return e;
}

sntp_state_t sntp_status(const sntp_t *s, uint64_t now, int64_t *utc_us, uint32_t *uncert_us)
{
    /* callers may ask for a time before the last sync (telemetry asks for its 1 s snapshot,
     * which can predate a sync by up to 1 s): age 0, not an unsigned wrap that reads as
     * "stale" and drops the wall time for that second */
    uint64_t age_us = now > s->last_sync_mono_us ? now - s->last_sync_mono_us : 0;
    /* DENIED stops polling, but a clock synchronised before the KoD stays usable as
     * free-running holdover until SNTP_HOLDOVER_MAX_S (TIME-03): DENIED is then returned
     * WITH a time; without an earlier sync, or after that bound, without one. */
    if (s->state == SNTP_UNSYNCED || (s->state == SNTP_DENIED &&
        (s->good == 0 || age_us > (uint64_t)SNTP_HOLDOVER_MAX_S * 1000000u))) {
        if (utc_us) *utc_us = 0;
        if (uncert_us) *uncert_us = 0;
        return s->state;
    }
    if (utc_us) *utc_us = (int64_t)now + s->base_us;
    if (uncert_us) *uncert_us = s->base_uncert_us + (uint32_t)((age_us / 1000000u) * SNTP_DRIFT_PPM);
    if (s->state == SNTP_DENIED) return SNTP_DENIED;
    if (age_us <= 3ull * SNTP_POLL_S * 1000000u) return SNTP_SYNCED;
    if (age_us <= (uint64_t)SNTP_HOLDOVER_MAX_S * 1000000u) return SNTP_HOLDOVER;
    return SNTP_STALE;
}
