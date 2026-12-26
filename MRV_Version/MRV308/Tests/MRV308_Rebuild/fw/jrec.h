/* MRV308_Rebuild - journal record formats of diagnostic jobs and the logic that only needs
 * the journal: rebuilding a job interrupted by power loss, and reading a job's 1 s samples
 * back from its checkpoints. Split out of jobs.c so it can be tested on the host
 * (fw/test/test_recovery.c) without the FPGA, iperf3 or telemetry code.
 * STATUS: written offline 2026-12-04, not compiled. Formats: docs/03 §4. */
#ifndef JREC_H
#define JREC_H
#include <stdint.h>
#include "journal.h"

enum { JK_NONE = 0, JK_PING = 1, JK_IPERF_SERVER = 2, JK_IPERF_CLIENT = 3 };
enum { JS_IDLE = 0, JS_STARTING = 1, JS_RUNNING = 2, JS_DONE = 3, JS_FAILED = 4, JS_CANCELLED = 5,
       JS_INTERRUPTED = 6 };                   /* only in the journal: rebuilt from a checkpoint at boot */
#define JOB_REASON_INTERRUPTED (-2)            /* power loss or reset while the job ran */
#define CKPT_SAMPLES 10                        /* 1 s samples per checkpoint = checkpoint period, s */

#pragma pack(push, 1)
typedef struct {                           /* JOB_SUMMARY payload, 208 bytes */
    uint32_t job_id, boot_id, fpga_build, mcu_build;
    uint8_t  kind, proto, dir, result; int16_t reason;
    uint32_t initiator, local_ip, peer_ip; uint16_t local_port, peer_port;
    int64_t  start_utc, end_utc; uint8_t utc_valid;
    uint64_t start_mono, end_mono;
    uint32_t time_s, len; uint64_t bitrate;
    uint64_t bytes;
    uint32_t packets, lost, ooo, jitter_q16, retx;
    uint32_t rtt_min, rtt_mean, rtt_max, ping_sent, ping_recv;
    uint8_t  link_speed, duplex;
    uint32_t ctr_before[6], ctr_after[6];
    uint16_t nsamples; uint8_t detail_available;
    char     peer_version[16];
    uint32_t det_seq;                      /* first CHECKPOINT record of the job in the detail ring */
} jsum_t;
/* JOB CHECKPOINT payload, 184 bytes, detail ring. Written when a job starts running, every
 * CKPT_SAMPLES s while it runs, and once more at the end if samples remain. It is both the
 * job's interval detail (s[] = payload bytes of seconds first+1 .. first+count) and, if power
 * fails, the source of the summary rebuilt at the next boot (LOG-03). */
typedef struct {
    uint32_t job_id, fpga_build;
    uint8_t  kind, proto, dir, final;
    uint16_t first, count;
    uint32_t initiator, peer_ip; uint16_t peer_port, pad0;
    int64_t  start_utc; uint8_t utc_valid, pad1[3];
    uint64_t start_mono, now_mono;
    uint32_t time_s, len; uint64_t bitrate;
    uint64_t bytes;
    uint32_t packets, lost, ooo, jitter_q16, retx;
    uint32_t ping_sent, ping_recv, rtt_min, rtt_max, rtt_mean;
    uint32_t ctr_before[6];
    uint32_t s[CKPT_SAMPLES];
} jckpt_t;
typedef struct { uint32_t reset_flags, fpga_build, mcu_build; uint64_t mono_us; } jboot_t;
#pragma pack(pop)
typedef char size_check_jsum[(sizeof(jsum_t) == 208 && sizeof(jsum_t) <= JR_RECORD - 24) ? 1 : -1];
typedef char size_check_jckpt[(sizeof(jckpt_t) == 184) ? 1 : -1];

/* Called at boot after both rings are mounted and BEFORE this boot's BOOT record. If the
 * newest checkpoint belongs to a job of the previous boot that has no summary, a summary is
 * rebuilt from it (result interrupted, reason -2) and appended under that boot.
 * Returns 1 = rebuilt, 0 = nothing to do, -1 = the append failed. scratch: JR_RECORD bytes. */
int jrec_recover_interrupted(jr_ring_t *sum, jr_ring_t *det, uint32_t mcu_build, uint16_t local_port, uint8_t *scratch);

/* The JOB_SUMMARY with this seq; 0 = found. */
int jrec_read_sum(jr_ring_t *sum, uint32_t seq, jsum_t *s, uint8_t *scratch);

/* Up to max samples of the job from sample index `from` (0-based: sample k is second k+1),
 * read from its checkpoints. t[i] = second, bytes[i] = payload bytes. Returns the number of
 * samples copied; *complete = 0 if any sample of [from, min(from+max, nsamples)) is missing
 * (overwritten by the ring, or a checkpoint append that failed). */
unsigned jrec_samples(jr_ring_t *det, const jsum_t *s, uint32_t from, uint32_t max,
                      uint16_t *t, uint32_t *bytes, int *complete, uint8_t *scratch);

#endif
