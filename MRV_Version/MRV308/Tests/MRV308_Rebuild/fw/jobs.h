/* MRV308_Rebuild - diagnostic jobs: one throughput/ping job at a time (WEB-06, TEST-*, LOG-01). */
#ifndef JOBS_H
#define JOBS_H
#include <stdint.h>
#include "jsonw.h"
#include "netif.h"
#include "iperf3_ctrl.h"
#include "sntp.h"
#include "jrec.h"                              /* JK_*, JS_*, CKPT_SAMPLES, journal record formats */

#define MBX_NTP_PORT 50123u                    /* mailbox port A: SNTP client source port */

typedef struct {
    uint32_t id, initiator;                    /* initiator: session hash, 0 = PC-initiated iperf3 */
    uint8_t  kind, state, udp, reverse;        /* reverse: board -> peer */
    uint32_t peer_ip; uint16_t peer_port;
    uint64_t start_mono, end_mono;             /* board us */
    int64_t  start_utc, end_utc;               /* us, valid per utc_valid */
    uint8_t  utc_valid;                        /* 0 invalid, 1 synced, 2 holdover (TIME-03) */
    uint32_t time_s, len; uint64_t bitrate;
    /* results */
    uint64_t bytes; uint32_t packets, lost, ooo, jitter_q16, retx;
    uint32_t ping_sent, ping_recv, rtt_min, rtt_max; uint64_t rtt_sum; uint16_t ping_count;
    int16_t  reason;
    char     peer_version[16];
    uint32_t ctr_before[6], ctr_after[6];
    /* interval detail: samples go to the journal with each checkpoint, RAM keeps one period */
    uint16_t nsamples, ckpt_samples;           /* taken / already written to a checkpoint */
    uint32_t s_ring[CKPT_SAMPLES];             /* payload bytes of second k+1 at [k % CKPT_SAMPLES] */
    uint32_t det_seq;                          /* first CHECKPOINT record of this job, 0 = none */
    uint32_t last_ckpt_ms;
} job_t;

void jobs_init(uint32_t boot_id, sntp_t *ntp);
int  jobs_busy(void);
int  jobs_start_ping(uint32_t target, uint16_t count, uint16_t size, uint16_t interval_ms,
                     uint32_t timeout_ms, uint32_t initiator);
int  jobs_start_iperf_client(uint32_t peer, uint16_t port, const iperf3_params_t *p, uint32_t initiator);
void jobs_stop(void);
void jobs_poll(const slot_status_t st[NSLOTS]);
int  jobs_on_udp(uint32_t ip, uint16_t pport, uint16_t lport, const uint8_t *p, size_t n);  /* 1 = consumed */
void jobs_render_current(jw_t *w);
/* /api/journal: compact rows (column names in /api/meta "journal_cols"); stops early when the
 * response buffer is nearly full. Returns the cursor for the next (older) page. */
uint32_t jobs_render_journal(jw_t *w, uint32_t before_seq, unsigned n);
int  jobs_render_journal_rec(jw_t *w, uint32_t seq);   /* full summary; -1 = no such record */
int  jobs_render_journal_ivl(jw_t *w, uint32_t seq, uint32_t from);   /* 1 s samples from..from+39 */
void jobs_render_journal_info(jw_t *w);
void jobs_journal_occ(uint32_t o[4]);   /* MON-10: summary valid, summary CRC errors at mount, detail valid, detail CRC errors */
void jobs_journal_mount(void);
uint32_t jobs_boot_id(void);

#endif
