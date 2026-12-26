/* MRV308_Rebuild - host unit tests for fw/jrec.c: rebuilding jobs interrupted by power loss,
 * and reading interval samples back from checkpoints (test plan L-2 groundwork, LOG-01/03).
 * STATUS: written offline 2026-12-04, not compiled, not run. Plain C99:
 *   gcc -std=c99 -Wall -Wextra -O1 -I.. test_recovery.c ../jrec.c ../journal.c -o test_recovery
 *
 * The real journal.c and jrec.c run on a RAM model of NOR Flash. A small harness writes the
 * same record sequence as fw/jobs.c: at mount, recovery and then this boot's BOOT record
 * (boot ID = summary next_seq); per job a CHECKPOINT when it starts running, one every 10
 * one-second samples, a final one if samples remain, then the JOB_SUMMARY. A power cut is a
 * remount at any point between those writes.
 *
 *  R1  blank Flash: nothing to rebuild         R2  completed job: nothing rebuilt, detail complete
 *  R3  cut right after the start checkpoint: rebuilt, 0 samples, all LOG-01 fields from it
 *  R4  cut after 3 periodic checkpoints (+7 samples never written): 30 samples, totals and end
 *      time of the last checkpoint, every sample readable
 *  R5  the next power-ups rebuild nothing more  R6  earlier job of the same boot completed
 *  R7  a completed job is followed by a completed short ping: nothing rebuilt
 *  R8  power cut during the rebuild itself: rebuilt exactly once at the next boot
 *  R9  a long job overwrote its own early checkpoints: detail reported incomplete, the newest
 *      samples still exact                     R10 a failed checkpoint append: a gap, reported
 *  R11 job without valid wall time             R12 paging 40 samples at a time */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "jrec.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* --------------------------------------------------------------------- Flash model */
#define SUM_BASE 0x390000u
#define DET_BASE 0x3D8000u
#define END      0x3F0000u
static uint8_t fl[END - SUM_BASE];
static int cut_next = -1;               /* next program writes only this many bytes */
static int fail_next;                   /* next program reports an error */
static int m_read(void *u, uint32_t a, void *d, size_t n) { (void)u; if (a < SUM_BASE || a + n > END) return -1; memcpy(d, &fl[a - SUM_BASE], n); return 0; }
static int m_prog(void *u, uint32_t a, const void *s, size_t n)
{
    const uint8_t *p = (const uint8_t *)s; size_t i, k = n;
    (void)u;
    if (a < SUM_BASE || a + n > END || n > 256 || (a % 256) + n > 256) return -1;
    if (fail_next) { fail_next = 0; return -1; }
    if (cut_next >= 0) { if ((size_t)cut_next < n) k = (size_t)cut_next; cut_next = -1; }
    for (i = 0; i < k; i++) fl[a - SUM_BASE + i] &= p[i];
    return 0;
}
static int m_erase(void *u, uint32_t a) { (void)u; if (a < SUM_BASE || a + 4096 > END || (a % 4096)) return -1; memset(&fl[a - SUM_BASE], 0xFF, 4096); return 0; }
static const jr_flash_t F = { 0, m_read, m_prog, m_erase };

/* --------------------------------------------------------------------- firmware model */
static jr_ring_t sum, det;
static uint32_t det_sectors = 8, boot_id;
static uint8_t scratch[JR_RECORD];
#define MCU_BUILD 0x00000107u
#define LPORT 5201u
static uint32_t smp(uint32_t k) { return 117000000u + k * 13u; }   /* payload bytes of sample k */

static void blank(uint32_t dsec) { memset(fl, 0xFF, sizeof fl); det_sectors = dsec; cut_next = -1; fail_next = 0; }

/* power-up: mount, recover, BOOT record (fw/jobs.c jobs_journal_mount). Returns the recovery
 * result; with stop_after_recover the power fails again before the BOOT record. */
static int power_up(int stop_after_recover)
{
    jboot_t b; int r;
    CHECK(jr_mount(&sum, &F, SUM_BASE, 8) == 0 && jr_mount(&det, &F, DET_BASE, det_sectors) == 0, "mount");
    r = jrec_recover_interrupted(&sum, &det, MCU_BUILD, (uint16_t)LPORT, scratch);
    if (stop_after_recover) return r;
    boot_id = sum.next_seq;
    memset(&b, 0, sizeof b); b.mcu_build = MCU_BUILD;
    (void)jr_append(&sum, JR_T_BOOT, boot_id, &b, sizeof b);
    return r;
}

typedef struct { uint32_t id; uint16_t nsamples, ckpt_samples; uint32_t det_seq; uint8_t kind, utc_valid; uint64_t start_mono; int64_t start_utc; } mjob_t;

static void checkpoint(mjob_t *j, uint8_t final, uint64_t now_mono)    /* fw/jobs.c checkpoint() */
{
    jckpt_t c; unsigned k; uint32_t seq;
    memset(&c, 0, sizeof c);
    c.job_id = j->id; c.fpga_build = 0x6D2C19A4u; c.kind = j->kind; c.proto = j->kind == JK_PING ? 1 : 6; c.dir = 0; c.final = final;
    c.first = j->ckpt_samples; c.count = (uint16_t)(j->nsamples - j->ckpt_samples);
    for (k = 0; k < c.count; k++) c.s[k] = smp(c.first + k);
    c.initiator = 0; c.peer_ip = 0xC0A8010Au; c.peer_port = 40000;
    c.start_utc = j->start_utc; c.utc_valid = j->utc_valid; c.start_mono = j->start_mono; c.now_mono = now_mono;
    c.time_s = 60; c.len = 131072; c.bitrate = 0;
    c.bytes = 0; for (k = 0; k < j->nsamples; k++) c.bytes += smp(k);
    c.packets = j->nsamples * 1000u; c.retx = j->nsamples;
    c.ctr_before[0] = 111; c.ctr_before[5] = 666;
    seq = jr_append(&det, JR_T_CHECKPOINT, boot_id, &c, sizeof c);
    if (seq && !j->det_seq) j->det_seq = seq;
    j->ckpt_samples = j->nsamples;                    /* advanced even if the append failed */
}
static mjob_t start_job(uint32_t id, uint8_t kind, uint8_t utc_valid)
{
    mjob_t j; memset(&j, 0, sizeof j);
    j.id = id; j.kind = kind; j.utc_valid = utc_valid; j.start_mono = 50000000ull * id;
    j.start_utc = utc_valid ? 1796300000000000LL + (int64_t)id * 1000000 : 0;
    checkpoint(&j, 0, j.start_mono);                   /* when the job starts running */
    return j;
}
static void run_samples(mjob_t *j, unsigned n)        /* 1 s samples with a checkpoint every 10 */
{
    unsigned i;
    for (i = 0; i < n; i++) {
        j->nsamples++;
        if (j->nsamples - j->ckpt_samples >= CKPT_SAMPLES) checkpoint(j, 0, j->start_mono + j->nsamples * 1000000ull);
    }
}
static void finish_job(mjob_t *j)                     /* fw/jobs.c job_finish() */
{
    jsum_t s;
    if (j->nsamples > j->ckpt_samples) checkpoint(j, 1, j->start_mono + j->nsamples * 1000000ull);
    memset(&s, 0, sizeof s);
    s.job_id = j->id; s.boot_id = boot_id; s.kind = j->kind; s.result = 0;
    s.nsamples = j->nsamples; s.det_seq = j->det_seq; s.detail_available = j->det_seq != 0;
    s.start_mono = j->start_mono; s.end_mono = j->start_mono + j->nsamples * 1000000ull;
    (void)jr_append(&sum, JR_T_JOB_SUMMARY, boot_id, &s, sizeof s);
}

/* the newest JOB_SUMMARY (seq returned via *seq), and how many summaries a job id has */
static int newest_summary(jsum_t *s, uint32_t *seq)
{
    uint32_t q;
    for (q = sum.next_seq - 1; q >= 1; q--) { if (jrec_read_sum(&sum, q, s, scratch) == 0) { *seq = q; return 0; } if (q == 1) break; }
    return -1;
}
static unsigned summaries_of(uint32_t job_id, uint32_t boot)
{
    jsum_t s; uint32_t q; unsigned n = 0;
    for (q = 1; q < sum.next_seq; q++) if (jrec_read_sum(&sum, q, &s, scratch) == 0 && s.job_id == job_id && s.boot_id == boot) n++;
    return n;
}
static int samples_ok(const jsum_t *s, uint32_t from, uint32_t max, unsigned expect_n, int expect_complete)
{
    uint16_t t[64]; uint32_t b[64]; int complete; unsigned n, i;
    n = jrec_samples(&det, s, from, max, t, b, &complete, scratch);
    if (n != expect_n || complete != expect_complete) { printf("  samples from %u: n=%u complete=%d (expected %u/%d)\n", from, n, complete, expect_n, expect_complete); return 0; }
    for (i = 0; i < n; i++) if (b[i] != smp(t[i] - 1u)) { printf("  sample t=%u bytes %u\n", t[i], b[i]); return 0; }
    return 1;
}

/* ===================================================================== tests */
static void r1_blank(void)
{
    blank(8);
    CHECK(power_up(0) == 0, "R1 blank Flash: nothing to rebuild");
    CHECK(power_up(0) == 0, "R1 second power-up: still nothing");
}

static void r2_completed(void)
{
    mjob_t j; jsum_t s; uint32_t q;
    blank(8); power_up(0);
    j = start_job(1, JK_IPERF_CLIENT, 1); run_samples(&j, 35); finish_job(&j);
    CHECK(power_up(0) == 0, "R2 completed job: nothing rebuilt");
    CHECK(newest_summary(&s, &q) == 0 && s.result == 0 && s.nsamples == 35, "R2 its summary is the newest");
    CHECK(samples_ok(&s, 0, 40, 35, 1), "R2 all 35 samples readable, complete");
}

static void r3_cut_after_start(void)
{
    mjob_t j; jsum_t s; uint32_t q, job_boot; unsigned i; int ff = 1;
    blank(8); power_up(0); job_boot = boot_id;
    j = start_job(1, JK_PING, 1);
    CHECK(power_up(0) == 1, "R3 cut after the start checkpoint: rebuilt");
    CHECK(newest_summary(&s, &q) == 0, "R3 a summary exists");
    CHECK(s.job_id == 1 && s.boot_id == job_boot && s.result == JS_INTERRUPTED - JS_DONE && s.reason == JOB_REASON_INTERRUPTED,
          "R3 job 1 of the boot it ran in, result interrupted, reason -2");
    CHECK(s.nsamples == 0 && s.det_seq == j.det_seq && s.detail_available == 1, "R3 0 samples, detail points at its checkpoint");
    CHECK(s.start_mono == j.start_mono && s.end_mono == j.start_mono && s.end_utc == s.start_utc && s.utc_valid == 1, "R3 end = start checkpoint time");
    CHECK(s.mcu_build == MCU_BUILD && s.fpga_build == 0x6D2C19A4u && s.local_port == LPORT && s.peer_ip == 0xC0A8010Au && s.proto == 1, "R3 builds, ports, peer, protocol");
    CHECK(s.ctr_before[0] == 111 && s.ctr_before[5] == 666, "R3 before-counters kept");
    for (i = 0; i < 6; i++) if (s.ctr_after[i] != 0xFFFFFFFFu) ff = 0;
    CHECK(ff, "R3 after-counters marked unknown (0xFFFFFFFF -> null in /api/journal/rec)");
    CHECK(summaries_of(1, job_boot) == 1, "R3 exactly one summary for the job");
}

static void r4_cut_after_checkpoints(void)
{
    mjob_t j; jsum_t s; uint32_t q, k; uint64_t total = 0;
    blank(8); power_up(0);
    j = start_job(1, JK_IPERF_CLIENT, 1); run_samples(&j, 37);          /* checkpoints at 10, 20, 30 */
    CHECK(power_up(0) == 1, "R4 rebuilt");
    newest_summary(&s, &q);
    for (k = 0; k < 30; k++) total += smp(k);
    CHECK(s.nsamples == 30 && s.bytes == total && s.packets == 30000 && s.retx == 30, "R4 totals of the last checkpoint (30 samples)");
    CHECK(s.end_mono == j.start_mono + 30000000ull && s.end_utc == s.start_utc + 30000000LL, "R4 end time = last checkpoint, also in UTC");
    CHECK(s.det_seq == j.det_seq, "R4 detail starts at the start checkpoint");
    CHECK(samples_ok(&s, 0, 40, 30, 1), "R4 30 samples readable, complete; the 7 unwritten are not claimed");
}

static void r5_no_repeat(void)
{
    mjob_t j; uint32_t job_boot;
    blank(8); power_up(0); job_boot = boot_id;
    j = start_job(1, JK_IPERF_CLIENT, 1); run_samples(&j, 15);
    CHECK(power_up(0) == 1, "R5 first power-up rebuilds");
    CHECK(power_up(0) == 0 && power_up(0) == 0, "R5 later power-ups rebuild nothing");
    CHECK(summaries_of(1, job_boot) == 1, "R5 still exactly one summary");
}

static void r6_earlier_job_same_boot(void)
{
    mjob_t a, b; jsum_t s; uint32_t q, job_boot;
    blank(8); power_up(0); job_boot = boot_id;
    a = start_job(1, JK_PING, 1); run_samples(&a, 0); finish_job(&a);
    b = start_job(2, JK_IPERF_CLIENT, 1); run_samples(&b, 12);
    CHECK(power_up(0) == 1, "R6 job 2 rebuilt although job 1 of the same boot has a summary");
    CHECK(newest_summary(&s, &q) == 0 && s.job_id == 2 && s.nsamples == 10, "R6 job 2, 10 samples");
    CHECK(summaries_of(1, job_boot) == 1 && summaries_of(2, job_boot) == 1, "R6 one summary each");
}

static void r7_completed_then_ping(void)
{
    mjob_t a, b;
    blank(8); power_up(0);
    a = start_job(1, JK_IPERF_CLIENT, 1); run_samples(&a, 25); finish_job(&a);
    b = start_job(2, JK_PING, 1); finish_job(&b);
    CHECK(power_up(0) == 0, "R7 both completed: nothing rebuilt");
}

static void r8_cut_during_rebuild(void)
{
    mjob_t j; uint32_t job_boot;
    blank(8); power_up(0); job_boot = boot_id;
    j = start_job(1, JK_IPERF_CLIENT, 1); run_samples(&j, 20);
    cut_next = 100;                                    /* power fails while the rebuilt summary is written */
    CHECK(power_up(1) == -1, "R8 torn rebuild reported");
    CHECK(power_up(0) == 1, "R8 the next power-up rebuilds it");
    CHECK(summaries_of(1, job_boot) == 1, "R8 exactly one valid summary");
    (void)j;
}

static void r9_long_job_wrapped(void)
{
    mjob_t j; jsum_t s; uint32_t q;
    blank(4);                                          /* 64 slots: keeps 32..47 records */
    power_up(0);
    j = start_job(1, JK_IPERF_CLIENT, 1); run_samples(&j, 600);          /* 61 checkpoints */
    CHECK(power_up(0) == 1, "R9 rebuilt");
    newest_summary(&s, &q);
    CHECK(s.nsamples == 600 && s.det_seq > j.det_seq, "R9 600 samples; detail now starts at the oldest surviving checkpoint");
    CHECK(samples_ok(&s, 0, 40, 0, 0), "R9 the first window is gone and reported incomplete");
    CHECK(samples_ok(&s, 560, 40, 40, 1), "R9 the newest 40 samples are exact and complete");
}

static void r10_failed_checkpoint(void)
{
    mjob_t j; jsum_t s; uint32_t q; uint16_t t[64]; uint32_t b[64]; int complete; unsigned n;
    blank(8); power_up(0);
    j = start_job(1, JK_IPERF_CLIENT, 1);
    run_samples(&j, 10);                               /* checkpoint 1..10 */
    fail_next = 1; run_samples(&j, 10);                /* checkpoint 11..20 fails */
    run_samples(&j, 15); finish_job(&j);               /* 21..30, then final 31..35 */
    CHECK(newest_summary(&s, &q) == 0 && s.nsamples == 35, "R10 summary of 35 samples");
    n = jrec_samples(&det, &s, 0, 40, t, b, &complete, scratch);
    CHECK(n == 25 && !complete && t[9] == 10 && t[10] == 21 && t[24] == 35 && b[10] == smp(20), "R10 seconds 11..20 missing, reported incomplete, the rest exact");
}

static void r11_no_wall_time(void)
{
    mjob_t j; jsum_t s; uint32_t q;
    blank(8); power_up(0);
    j = start_job(1, JK_IPERF_CLIENT, 0); run_samples(&j, 10);
    CHECK(power_up(0) == 1 && newest_summary(&s, &q) == 0 && s.utc_valid == 0 && s.start_utc == 0 && s.end_utc == 0, "R11 no wall time: UTC fields invalid, not invented");
    (void)j;
}

static void r12_paging(void)
{
    mjob_t j; jsum_t s; uint32_t q;
    blank(8); power_up(0);
    j = start_job(1, JK_IPERF_CLIENT, 1); run_samples(&j, 95); finish_job(&j);
    newest_summary(&s, &q);
    CHECK(samples_ok(&s, 0, 40, 40, 1) && samples_ok(&s, 40, 40, 40, 1) && samples_ok(&s, 80, 40, 15, 1), "R12 pages of 40, 40, 15");
    CHECK(samples_ok(&s, 95, 40, 0, 1), "R12 past the end: empty and complete");
    (void)j;
}

int main(void)
{
    r1_blank(); r2_completed(); r3_cut_after_start(); r4_cut_after_checkpoints(); r5_no_repeat(); r6_earlier_job_same_boot();
    r7_completed_then_ping(); r8_cut_during_rebuild(); r9_long_job_wrapped(); r10_failed_checkpoint(); r11_no_wall_time(); r12_paging();
    printf("test_recovery: %d checks, %d failures -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
