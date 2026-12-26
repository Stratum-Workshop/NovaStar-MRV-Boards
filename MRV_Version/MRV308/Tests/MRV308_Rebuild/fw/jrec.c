/* MRV308_Rebuild - interrupted-job recovery and checkpoint sample reading. See jrec.h.
 * STATUS: written offline 2026-12-04 (moved from jobs.c unchanged in behaviour), not
 * compiled; host tests in fw/test/test_recovery.c. */
#include "jrec.h"
#include <string.h>

int jrec_read_sum(jr_ring_t *sum, uint32_t seq, jsum_t *s, uint8_t *rec)
{
    const jr_hdr_t *h = (const jr_hdr_t *)rec;
    if (seq == 0 || seq >= sum->next_seq) return -1;
    if (jr_read_seq(sum, seq, rec) || h->type != JR_T_JOB_SUMMARY) return -1;
    memcpy(s, rec + sizeof(jr_hdr_t), sizeof *s);
    return 0;
}

/* A job that was running when power failed has CHECKPOINT records but no summary. It can
 * only be the last job of the previous boot, so it is found from the two newest records:
 * newest detail record = a checkpoint of boot B, newest summary-ring record = boot B's BOOT
 * record or a summary of an earlier job of B (job IDs grow within a boot). */
int jrec_recover_interrupted(jr_ring_t *sum, jr_ring_t *det, uint32_t mcu_build, uint16_t local_port, uint8_t *rec)
{
    const jr_hdr_t *h = (const jr_hdr_t *)rec;
    jckpt_t c; jsum_t s;
    uint32_t last_boot, last_job = 0, first_seq, jid, k;
    if (sum->next_seq <= 1 || det->next_seq <= 1) return 0;
    if (jr_read_seq(sum, sum->next_seq - 1, rec)) return 0;
    last_boot = h->boot_id;
    if (h->type == JR_T_JOB_SUMMARY) memcpy(&last_job, rec + sizeof(jr_hdr_t), 4);
    else if (h->type != JR_T_BOOT) return 0;
    if (jr_read_seq(det, det->next_seq - 1, rec) || h->type != JR_T_CHECKPOINT || h->boot_id != last_boot) return 0;
    memcpy(&c, rec + sizeof(jr_hdr_t), sizeof c);
    if (c.job_id <= last_job) return 0;                 /* its summary was written */
    /* first checkpoint of the job: walk back over consecutive records of the same job,
     * stopping where the ring has overwritten them (at most the ring, ~0.2 s at boot) */
    first_seq = det->next_seq - 1;
    for (k = 0; k < det->sectors * JR_PER_SECTOR && first_seq > 1; k++) {
        if (jr_read_seq(det, first_seq - 1, rec) || h->type != JR_T_CHECKPOINT || h->boot_id != last_boot) break;
        memcpy(&jid, rec + sizeof(jr_hdr_t), 4);
        if (jid != c.job_id) break;
        first_seq--;
    }
    memset(&s, 0, sizeof s);
    s.job_id = c.job_id; s.boot_id = last_boot; s.fpga_build = c.fpga_build; s.mcu_build = mcu_build;
    s.kind = c.kind; s.proto = c.proto; s.dir = c.dir;
    s.result = (uint8_t)(JS_INTERRUPTED - JS_DONE); s.reason = JOB_REASON_INTERRUPTED;
    s.initiator = c.initiator; s.peer_ip = c.peer_ip; s.local_port = local_port; s.peer_port = c.peer_port;
    s.start_utc = c.start_utc; s.utc_valid = c.utc_valid;
    s.end_utc = c.utc_valid ? c.start_utc + (int64_t)(c.now_mono - c.start_mono) : 0;   /* = last checkpoint */
    s.start_mono = c.start_mono; s.end_mono = c.now_mono;
    s.time_s = c.time_s; s.len = c.len; s.bitrate = c.bitrate; s.bytes = c.bytes;
    s.packets = c.packets; s.lost = c.lost; s.ooo = c.ooo; s.jitter_q16 = c.jitter_q16; s.retx = c.retx;
    s.rtt_min = c.rtt_min; s.rtt_mean = c.rtt_mean; s.rtt_max = c.rtt_max; s.ping_sent = c.ping_sent; s.ping_recv = c.ping_recv;
    memcpy(s.ctr_before, c.ctr_before, sizeof s.ctr_before);
    memset(s.ctr_after, 0xFF, sizeof s.ctr_after);      /* unknown: rendered as null */
    s.nsamples = (uint16_t)(c.first + c.count); s.detail_available = 1; s.det_seq = first_seq;
    return jr_append(sum, JR_T_JOB_SUMMARY, last_boot, &s, sizeof s) ? 1 : -1;
}

unsigned jrec_samples(jr_ring_t *det, const jsum_t *s, uint32_t from, uint32_t max,
                      uint16_t *t, uint32_t *bytes, int *complete, uint8_t *rec)
{
    const jr_hdr_t *h = (const jr_hdr_t *)rec;
    jckpt_t c;
    uint32_t ds, idx = from, end = from + max, k, n = 0;
    *complete = 1;
    if (end > s->nsamples) end = s->nsamples;
    if (idx >= end) return 0;
    if (!s->det_seq) { *complete = 0; return 0; }
    /* the job's checkpoints are consecutive in the ring from det_seq (one job at a time,
     * nothing else writes that ring) */
    for (ds = s->det_seq; idx < end && ds < det->next_seq && ds - s->det_seq < det->sectors * JR_PER_SECTOR; ds++) {
        if (jr_read_seq(det, ds, rec) || h->type != JR_T_CHECKPOINT || h->boot_id != s->boot_id) { *complete = 0; break; }
        memcpy(&c, rec + sizeof(jr_hdr_t), sizeof c);
        if (c.job_id != s->job_id || c.count > CKPT_SAMPLES) { *complete = 0; break; }
        if ((uint32_t)c.first + c.count <= idx) continue;            /* before the window */
        if (c.first > idx) { *complete = 0; idx = c.first; }          /* a lost checkpoint: gap */
        for (k = idx - c.first; k < c.count && idx < end; k++, idx++, n++) {
            t[n] = (uint16_t)(idx + 1u); bytes[n] = c.s[k];
        }
    }
    if (idx < end) *complete = 0;
    return n;
}
