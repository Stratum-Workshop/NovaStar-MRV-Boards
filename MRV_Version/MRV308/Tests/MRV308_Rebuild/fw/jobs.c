/* MRV308_Rebuild - diagnostic jobs, iperf3 hooks, ping, journal glue.
 * STATUS: written offline 2026-12-03, not compiled.
 * Host unit tests: fw/test/test_jobs.c G1-G9 (written 2026-12-04, not compiled, not run).
 *
 * TCP slot 6 = iperf3 control, slot 7 = iperf3 data (tcp_engine). The data stream runs in
 * fast_path once armed; this file implements iperf3_ctrl's hooks against those registers
 * and records every completed / cancelled / failed job in the journal (LOG-01). */
#include "jobs.h"
#include "fpga_link.h"
#include "telemetry.h"
#include "journal.h"
#include "spiflash.h"
#include "hal.h"
#include "store.h"
#include <string.h>

#ifndef FW_BUILD
#define FW_BUILD 0u
#endif
#define IPERF_PORT 5201u

static job_t        job;
static iperf3_ctx_t ic;
static sntp_t      *ntp_ref;
static uint32_t     boot_id, next_job_id = 1, rnd;
static jr_ring_t    jr_sum, jr_det;
static uint8_t      fp_cache[80];          /* 0x0840..0x088F at fast_stop */
static uint8_t      fp_tcp, fp_armed;
static uint8_t      data_open;              /* slot 7 holds a connection of the current job */
static uint32_t     last_sample_ms, last_sample_bytes;
static uint32_t     ping_t0_ms, ping_limit_ms; /* ping watchdog: the FPGA engine must finish by then */

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint32_t rand32(void) { rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5; return rnd; }

/* ------------------------------------------------------------------ journal
 * Record formats (jsum_t, jckpt_t, jboot_t), interrupted-job recovery and checkpoint sample
 * reading live in jrec.c / jrec.h so that they can be tested on the host. */

static int f_read(void *u, uint32_t a, void *d, size_t n) { (void)u; return spiflash_read(a, d, n); }
static int f_prog(void *u, uint32_t a, const void *s, size_t n) { (void)u; return spiflash_program(a, s, n); }
static int f_erase(void *u, uint32_t a) { (void)u; return spiflash_erase4k(a); }

static uint8_t proto_of(uint8_t kind, uint8_t udp) { return kind == JK_PING ? 1 : (udp ? 17 : 6); }

static void recover_interrupted(void)
{
    (void)jrec_recover_interrupted(&jr_sum, &jr_det, FW_BUILD, (uint16_t)IPERF_PORT, store_page);
}

void jobs_journal_mount(void)
{
    jr_flash_t f = { 0, f_read, f_prog, f_erase };
    jboot_t b;
    jr_mount(&jr_sum, &f, PART_JSUM, JSUM_SECTORS);
    jr_mount(&jr_det, &f, PART_JDET, JDET_SECTORS);
    recover_interrupted();                  /* before this boot's BOOT record */
    boot_id = jr_sum.next_seq;              /* unique and monotonic across power cycles */
    b.reset_flags = hal_reset_flags(); b.fpga_build = fpga_rd32(FR_BUILD_ID); b.mcu_build = FW_BUILD;
    b.mono_us = board_us();
    (void)jr_append(&jr_sum, JR_T_BOOT, boot_id, &b, sizeof b);
}
uint32_t jobs_boot_id(void) { return boot_id; }

static void counters6(uint32_t out[6])
{   /* rx frames, tx frames, FCS errors, RX FIFO drops, TCP retransmissions, ARP failures */
    static const uint8_t idx[6] = { 0, 5, 2, 4, 18, 7 };
    unsigned i;
    for (i = 0; i < 6; i++) out[i] = (uint32_t)tm.c[idx[i]].total;
}

static void utc_now(int64_t *utc, uint8_t *valid)
{
    uint32_t unc; sntp_state_t s = sntp_status(ntp_ref, board_us(), utc, &unc);
    *valid = (s == SNTP_SYNCED) ? 1 : (s == SNTP_HOLDOVER || (s == SNTP_DENIED && *utc != 0)) ? 2 : 0;
    if (!*valid) *utc = 0;
}

static void job_begin(uint8_t kind, uint32_t peer, uint32_t initiator)
{
    memset(&job, 0, sizeof job);
    job.id = next_job_id++; job.kind = kind; job.state = JS_STARTING;
    job.peer_ip = peer; job.initiator = initiator;
    job.start_mono = board_us(); utc_now(&job.start_utc, &job.utc_valid);
    job.rtt_min = 0xFFFFFFFFu;
    job.last_ckpt_ms = hal_ms();
    counters6(job.ctr_before);
}

/* live fast-path totals from the 0x0840..0x088F block (same mapping as h_fast_read) */
static void fp_parse(const uint8_t *c, int sender, uint64_t *bytes, uint32_t *pk, uint32_t *lost,
                     uint32_t *ooo, uint32_t *jit, uint32_t *retx)
{
    uint64_t tx = ((uint64_t)be32(&c[16]) << 32) | be32(&c[20]);
    uint64_t rx = ((uint64_t)be32(&c[24]) << 32) | be32(&c[28]);
    *bytes = sender ? tx : rx;
    *retx  = be32(&c[36]);
    *pk    = sender ? be32(&c[32]) : be32(&c[64]);
    *lost  = be32(&c[68]); *ooo = be32(&c[72]); *jit = be32(&c[76]);
}
static int fp_sender(void)
{
    uint8_t m = fpga_rd8(FR_FP_MODE);
    return m == IPERF3_FP_TCP_SOURCE || m == IPERF3_FP_UDP_SOURCE;
}

/* One CHECKPOINT record: totals so far + the samples not yet written. A failed append
 * loses those samples (the summary's sample count then exceeds what the detail holds, and
 * /api/journal/ivl reports complete:false) but never blocks the job. */
static void checkpoint(uint8_t final)
{
    jckpt_t c; unsigned k; uint32_t seq;
    memset(&c, 0, sizeof c);
    c.job_id = job.id; c.fpga_build = tm.build_id; c.kind = job.kind; c.proto = proto_of(job.kind, job.udp);
    c.dir = job.kind == JK_PING ? 1u : job.reverse; c.final = final;
    c.first = job.ckpt_samples;
    c.count = (uint16_t)(job.nsamples - job.ckpt_samples);
    if (c.count > CKPT_SAMPLES) { c.first = (uint16_t)(job.nsamples - CKPT_SAMPLES); c.count = CKPT_SAMPLES; }
    for (k = 0; k < c.count; k++) c.s[k] = job.s_ring[(c.first + k) % CKPT_SAMPLES];
    c.initiator = job.initiator; c.peer_ip = job.peer_ip; c.peer_port = job.peer_port;
    c.start_utc = job.start_utc; c.utc_valid = job.utc_valid;
    c.start_mono = job.start_mono; c.now_mono = board_us();
    c.time_s = job.time_s; c.len = job.len; c.bitrate = job.bitrate;
    if (fp_armed) {                     /* locals: no pointers into the packed record (unaligned STRD faults) */
        uint8_t b[80]; uint64_t by; uint32_t pk, lo, oo, ji, rt;
        fpga_read(FR_FP_STATE, b, sizeof b);
        fp_parse(b, fp_sender(), &by, &pk, &lo, &oo, &ji, &rt);
        c.bytes = by; c.packets = pk; c.lost = lo; c.ooo = oo; c.jitter_q16 = ji; c.retx = rt;
    } else {
        c.bytes = job.bytes; c.packets = job.packets; c.lost = job.lost; c.ooo = job.ooo;
        c.jitter_q16 = job.jitter_q16; c.retx = job.retx;
    }
    c.ping_sent = job.ping_sent; c.ping_recv = job.ping_recv;
    c.rtt_min = job.ping_recv ? job.rtt_min : 0; c.rtt_max = job.rtt_max;
    c.rtt_mean = job.ping_recv ? (uint32_t)(job.rtt_sum / job.ping_recv) : 0;
    memcpy(c.ctr_before, job.ctr_before, sizeof c.ctr_before);
    seq = jr_append(&jr_det, JR_T_CHECKPOINT, boot_id, &c, sizeof c);
    if (seq && !job.det_seq) job.det_seq = seq;
    job.ckpt_samples = job.nsamples;
    job.last_ckpt_ms = hal_ms();
}

static void job_finish(uint8_t state, int16_t reason)
{
    jsum_t s; uint8_t v2;
    if (job.kind == JK_NONE || job.state >= JS_DONE) return;
    job.state = state; job.reason = reason;
    job.end_mono = board_us(); utc_now(&job.end_utc, &v2);
    if (v2 == 0) job.utc_valid = 0;
    counters6(job.ctr_after);
    memset(&s, 0, sizeof s);
    s.job_id = job.id; s.boot_id = boot_id; s.fpga_build = tm.build_id; s.mcu_build = FW_BUILD;
    s.kind = job.kind; s.proto = proto_of(job.kind, job.udp);
    s.dir = job.kind == JK_PING ? 1u : job.reverse;    /* 1 = board sends; a ping is always board -> peer */
    s.result = (uint8_t)(state - JS_DONE); s.reason = reason; s.initiator = job.initiator;
    /* local port of the control connection: 5201 as server, the client's own port as client
     * (it was always 5201 before), none for a ping. test_jobs.c G9 */
    s.local_ip = tm.ip; s.peer_ip = job.peer_ip; s.peer_port = job.peer_port;
    s.local_port = job.kind == JK_IPERF_SERVER ? (uint16_t)IPERF_PORT : job.kind == JK_IPERF_CLIENT ? ic.local_port : 0u;
    s.start_utc = job.start_utc; s.end_utc = job.end_utc; s.utc_valid = job.utc_valid;
    s.start_mono = job.start_mono; s.end_mono = job.end_mono;
    s.time_s = job.time_s; s.len = job.len; s.bitrate = job.bitrate; s.bytes = job.bytes;
    s.packets = job.packets; s.lost = job.lost; s.ooo = job.ooo; s.jitter_q16 = job.jitter_q16; s.retx = job.retx;
    s.rtt_min = job.ping_recv ? job.rtt_min : 0; s.rtt_max = job.rtt_max;
    s.rtt_mean = job.ping_recv ? (uint32_t)(job.rtt_sum / job.ping_recv) : 0;
    s.ping_sent = job.ping_sent; s.ping_recv = job.ping_recv;
    s.link_speed = tm.speed; s.duplex = tm.fdx;
    memcpy(s.ctr_before, job.ctr_before, sizeof s.ctr_before); memcpy(s.ctr_after, job.ctr_after, sizeof s.ctr_after);
    /* detail first (the remaining samples), so a summary never points at detail that was
     * not written; jobs that never checkpointed and have no samples write no detail */
    if (job.nsamples > job.ckpt_samples) checkpoint(1);
    s.nsamples = job.nsamples; s.detail_available = job.det_seq != 0; s.det_seq = job.det_seq;
    memcpy(s.peer_version, job.peer_version, sizeof s.peer_version);
    (void)jr_append(&jr_sum, JR_T_JOB_SUMMARY, boot_id, &s, sizeof s);
    /* release network resources the job held. A data connection still open (peer gone, a
     * failed or cancelled test) used to keep slot 7 until the idle timeout, and the next
     * test's data connection was refused meanwhile. test_jobs.c G6 */
    if (data_open) { (void)netif_cmd(SLOT_IPERF_DATA, state == JS_DONE ? TCP_CMD_CLOSE : TCP_CMD_ABORT); data_open = 0; }
    fpga_wr8(FR_TCP_LISTEN, 0x03);                      /* http + iperf, data_expect off */
    mbx_ports(MBX_NTP_PORT, 0);
}

/* job fields that come from the test parameters (board-side view) */
static void job_params(const iperf3_params_t *p, int server)
{
    job.udp = p->udp; job.time_s = p->time_s; job.len = p->len; job.bitrate = p->bandwidth_bps;
    job.reverse = server ? p->reverse : !p->reverse;     /* 1 = board sends */
}

/* ------------------------------------------------------------------ iperf3 hooks */
static uint16_t slot_tx_free(unsigned slot) { return (uint16_t)(fpga_rd16(FR_TCP_SLOT(slot) + 4) & 0x7FF); }

static int h_ctrl_send(void *u, const uint8_t *p, size_t n)
{
    (void)u;
    if (slot_tx_free(SLOT_IPERF_CTRL) < n) return -1;
    netif_tx(SLOT_IPERF_CTRL, p, n); netif_commit(SLOT_IPERF_CTRL);
    return 0;
}
static void h_ctrl_close(void *u) { (void)u; (void)netif_cmd(SLOT_IPERF_CTRL, TCP_CMD_CLOSE); }
/* Client role: the control connection uses ic.local_port (the port the journal records and
 * the UDP stream uses), the data connection the neighbouring port: same range, never equal. */
static int h_ctrl_connect(void *u, uint32_t ip, uint16_t port)
{ (void)u; return netif_connect(SLOT_IPERF_CTRL, ip, port, ic.local_port); }
static int h_data_connect(void *u, uint32_t ip, uint16_t port)
{
    int r;
    (void)u;
    r = netif_connect(SLOT_IPERF_DATA, ip, port, (uint16_t)(ic.local_port ^ 1u));
    if (r == 0) data_open = 1;
    return r;
}
static int h_data_send(void *u, const uint8_t *p, size_t n)
{
    (void)u;
    if (slot_tx_free(SLOT_IPERF_DATA) < n) return -1;
    netif_tx(SLOT_IPERF_DATA, p, n); netif_commit(SLOT_IPERF_DATA);
    return 0;
}
static int h_udp_send(void *u, uint32_t ip, uint16_t pport, uint16_t lport, const uint8_t *p, size_t n)
{ (void)u; return mbx_tx(ip, pport, lport, p, n); }

static int h_fast_arm(void *u, iperf3_fp_mode_t mode, const iperf3_params_t *p,
                      uint32_t peer_ip, uint16_t peer_port, uint16_t local_port)
{
    uint32_t pip = peer_ip, snd = 0, rcv = 0, t0, rate = 0;
    uint16_t pport = peer_port, lport = local_port, wnd = 0, mss = 1460;
    uint8_t  pws = 0, ours = 0, mac[8], b[4];
    int64_t  utc; uint8_t uv;
    (void)u;
    fp_tcp = (mode == IPERF3_FP_TCP_SINK || mode == IPERF3_FP_TCP_SOURCE);
    if (fp_tcp) netif_select(SLOT_IPERF_DATA, &pip, &pport, &lport, &snd, &rcv, &wnd, &pws, &mss, &ours);
    if (mss > 1460 || mss == 0) mss = 1460;

    fpga_wr32(FR_FP_PEER_IP, pip);                      /* next-hop MAC is latched for this IP */
    t0 = hal_ms();
    for (;;) {
        fpga_read(FR_FP_SEEN_MAC, mac, 8);
        if (mac[0] & 1u) break;
        if (hal_ms() - t0 > 50) return -1;              /* peer never seen: refuse */
    }
    fpga_write(FR_FP_PEER_MAC, &mac[2], 2);             /* MAC[47:32] */
    fpga_write(FR_FP_PEER_MAC + 2, &mac[4], 4);         /* MAC[31:0]  */

    b[0] = (uint8_t)mode; b[1] = (uint8_t)(ours | (p->udp_counters_64bit ? 2u : 0u)); b[2] = pws; b[3] = 0;
    fpga_write(FR_FP_MODE, b, 4);
    fpga_wr32(FR_FP_PORTS, ((uint32_t)lport << 16) | pport);
    fpga_wr32(FR_FP_SND, snd); fpga_wr32(FR_FP_RCV, rcv);
    fpga_wr32(FR_FP_MSS_WND, ((uint32_t)mss << 16) | wnd);
    fpga_wr32(FR_FP_UDP_LEN, p->udp ? (uint32_t)p->len << 16 : 0u);   /* TCP -l (e.g. 128 KiB) does not fit and is not used */
    if (p->bandwidth_bps && p->bandwidth_bps < 1000000000ull)
        rate = (uint32_t)((p->bandwidth_bps * 65536ull) / 1000000000ull);   /* bytes/8 ns, Q16 */
    fpga_wr32(FR_FP_RATE, rate);
    fpga_wr32(FR_FP_WIN_CAP, 262144u);
    fpga_wr32(FR_FP_MAX_MS, p->time_s * 1000u + 10000u);                   /* hardware safety bound */
    utc_now(&utc, &uv);
    fpga_wr32(FR_FP_SEC0, uv ? (uint32_t)(utc / 1000000) : 0u);
    if (fp_tcp && netif_cmd(SLOT_IPERF_DATA, TCP_CMD_FP_HANDOFF)) return -2;
    fpga_wr8(FR_FP_ENABLE, 1);
    fp_armed = 1;
    /* The job's start becomes the data start, for BOTH clocks: start_utc used to stay at the
     * control-connection time while start_mono moved here, so the two disagreed by the
     * handshake time. test_jobs.c G2 */
    job.start_mono = board_us(); utc_now(&job.start_utc, &job.utc_valid);
    last_sample_ms = hal_ms(); last_sample_bytes = 0;
    return 0;
}

static void h_fast_stop(void *u)
{
    uint32_t t0;
    (void)u;
    if (!fp_armed) return;
    fpga_wr8(FR_FP_STOP, 1);
    t0 = hal_ms();
    while (fpga_rd8(FR_FP_STATE) != 3u && hal_ms() - t0 < 2500u) hal_wdt_kick();   /* drain <= 1 s */
    fpga_read(FR_FP_STATE, fp_cache, sizeof fp_cache);
    /* Last interval sample: the bytes since the last 1 s sample, up to the stop (may be
     * shorter than 1 s). jobs_poll calls iperf3_poll before the sampler, so at the end of a
     * client test the 10th second was never sampled, and the samples never added up to the
     * total. job_finish writes it with the final checkpoint. test_jobs.c G1, G3 */
    if (job.state == JS_RUNNING && job.nsamples < 0xFFFFu && hal_ms() != last_sample_ms) {
        const uint8_t *q = &fp_cache[job.reverse ? 20 : 28];   /* low word of TX_PAY / RX_PAY */
        uint32_t lo = be32(q);
        job.s_ring[job.nsamples % CKPT_SAMPLES] = lo - last_sample_bytes;
        job.nsamples++;
        last_sample_bytes = lo; last_sample_ms = hal_ms();
    }
    if (fp_tcp) {                                        /* hand the connection back to the slow path */
        fpga_wr32(FR_TCP_FP_SND, be32(&fp_cache[8]));   /* SND_MAX */
        fpga_wr32(FR_TCP_FP_RCV, be32(&fp_cache[12]));  /* RCV_NXT */
        (void)netif_cmd(SLOT_IPERF_DATA, TCP_CMD_FP_RESUME);
    }
    fpga_wr8(FR_FP_ENABLE, 0);
    fp_armed = 0;
    job.end_mono = board_us();
}

static void h_fast_read(void *u, iperf3_fp_result_t *r)
{
    /* layout of fp_cache = registers 0x0840..0x088F */
    const uint8_t *c = fp_cache;
    uint64_t bytes; uint32_t pk, lost, ooo, jit, retx;
    (void)u;
    fp_parse(c, fp_sender(), &bytes, &pk, &lost, &ooo, &jit, &retx);
    memset(r, 0, sizeof *r);
    r->payload_bytes = bytes; r->retransmits = retx; r->packets = pk;
    r->lost = lost; r->out_of_order = ooo; r->jitter_us_q16 = jit;
    r->start_us = job.start_mono; r->end_us = job.end_mono;
    r->stop_reason = c[1];
    job.bytes = r->payload_bytes; job.packets = r->packets; job.lost = r->lost;
    job.ooo = r->out_of_order; job.jitter_q16 = r->jitter_us_q16; job.retx = r->retransmits;
}

static uint32_t h_now_ms(void *u) { (void)u; return hal_ms(); }
static uint32_t h_random(void *u) { (void)u; return rand32(); }
static uint8_t  h_busy(void *u) { (void)u; return hal_cpu_busy_pct(); }

static void h_event(void *u, iperf3_event_t ev)
{
    (void)u;
    switch (ev) {
    case IPERF3_EV_JOB_START:
        job_params(&ic.prm, ic.role == IPERF3_ROLE_SERVER);
        memcpy(job.peer_version, ic.prm.client_version, sizeof job.peer_version - 1);
        if (ic.role == IPERF3_ROLE_SERVER) {
            fpga_wr8(FR_TCP_LISTEN, 0x07);              /* data_expect: next SYN from the peer -> slot 7 */
            mbx_ports(MBX_NTP_PORT, IPERF_PORT);        /* UDP connect datagram -> mailbox */
        }
        break;
    case IPERF3_EV_JOB_RUNNING:   job.state = JS_RUNNING; checkpoint(0); break;   /* start checkpoint: an interrupted job is never lost */
    case IPERF3_EV_JOB_DONE:      job_finish(JS_DONE, 0); break;
    case IPERF3_EV_JOB_FAILED:    job_finish(JS_FAILED, (int16_t)ic.fail_reason); break;
    case IPERF3_EV_JOB_CANCELLED: job_finish(JS_CANCELLED, (int16_t)ic.fail_reason); break;
    default: break;                                      /* REFUSED_BUSY: nothing to record */
    }
}

/* ------------------------------------------------------------------ public */
void jobs_init(uint32_t bid, sntp_t *ntp)
{
    iperf3_hooks_t h;
    uint32_t uid[3];
    (void)bid;
    ntp_ref = ntp;
    hal_uid(uid); rnd = uid[0] ^ uid[1] ^ uid[2] ^ hal_ms() ^ 0x9E3779B9u; if (!rnd) rnd = 1;
    memset(&h, 0, sizeof h);
    h.ctrl_send = h_ctrl_send; h.ctrl_close = h_ctrl_close; h.ctrl_connect = h_ctrl_connect;
    h.data_connect = h_data_connect; h.data_send = h_data_send; h.udp_send = h_udp_send;
    h.fast_arm = h_fast_arm; h.fast_stop = h_fast_stop; h.fast_read = h_fast_read;
    h.now_ms = h_now_ms; h.random32 = h_random; h.cpu_busy_pct = h_busy; h.event = h_event;
    iperf3_init(&ic, &h);
    memset(&job, 0, sizeof job);
    fp_tcp = fp_armed = data_open = 0;
}

int jobs_busy(void) { return job.kind != JK_NONE && job.state < JS_DONE; }

int jobs_start_ping(uint32_t target, uint16_t count, uint16_t size, uint16_t interval_ms,
                    uint32_t timeout_ms, uint32_t initiator)
{
    if (jobs_busy()) return -1;
    if (!count || count > 1000 || size > 1024 || interval_ms < 10 || !timeout_ms || timeout_ms > 5000) return -2;
    job_begin(JK_PING, target, initiator);
    fpga_wr32(FR_PING_TARGET, target);
    fpga_wr32(FR_PING_ID_SIZE, ((uint32_t)(job.id & 0xFFFFu) << 16) | size);
    fpga_wr32(FR_PING_CNT_INT, ((uint32_t)count << 16) | interval_ms);
    fpga_wr32(FR_PING_TIMEOUT, timeout_ms * 1000u);
    fpga_wr8(FR_PING_GO, 1);
    job.state = JS_RUNNING; job.len = size; job.ping_count = count;
    ping_t0_ms = hal_ms();
    ping_limit_ms = (uint32_t)count * interval_ms + timeout_ms + 2000u;   /* engine stuck -> FAILED timeout */
    checkpoint(0);                                       /* start checkpoint */
    return 0;
}

/* Invalid parameters are refused (-2) before anything changes. They used to be found only
 * inside iperf3_client_start, after job_begin had already replaced the last job with an
 * empty "none / starting" one and used up a job id. A control connection the FPGA will not
 * open is a job that failed: it is journalled (reason 2) and shown as failed. test_jobs.c G8 */
int jobs_start_iperf_client(uint32_t peer, uint16_t port, const iperf3_params_t *p, uint32_t initiator)
{
    if (jobs_busy() || iperf3_busy(&ic)) return -1;
    if (!peer || !port || p->time_s == 0 || p->time_s > IPERF3_MAX_TIME_S ||
        (p->udp && (p->len < IPERF3_UDP_LEN_MIN || p->len > IPERF3_UDP_LEN_MAX))) return -2;
    job_begin(JK_IPERF_CLIENT, peer, initiator);
    job.peer_port = port;
    job_params(p, 0);
    if (iperf3_client_start(&ic, peer, port, p)) { job_finish(JS_FAILED, IPERF3_FAIL_PROTOCOL); return 0; }
    if (p->udp) mbx_ports(MBX_NTP_PORT, ic.local_port);  /* reply to our UDP connect */
    return 0;
}

void jobs_stop(void)
{
    if (!jobs_busy()) return;
    if (job.kind == JK_PING) { fpga_wr8(FR_PING_STOP, 1); job_finish(JS_CANCELLED, -1); }
    else if (iperf3_busy(&ic)) iperf3_cancel(&ic);        /* -> CANCELLED event -> journal */
    else job_finish(JS_CANCELLED, IPERF3_FAIL_LOCAL_CANCEL);  /* never stuck "running" */
}

int jobs_on_udp(uint32_t ip, uint16_t pport, uint16_t lport, const uint8_t *p, size_t n)
{
    if (!iperf3_busy(&ic)) return 0;
    if (lport != IPERF_PORT && lport != ic.local_port) return 0;
    iperf3_on_udp(&ic, ip, pport, lport, p, n);
    return 1;
}

/* BUSY is read BEFORE the result FIFO is drained. Read after it (as before), a last reply
 * pushed between the drain and the BUSY read was never counted: the job ended with one reply
 * short and one more "lost". VERIFY icmp_engine pushes the last result before clearing BUSY.
 * test_jobs.c G4 */
static void poll_ping(void)
{
    uint8_t r[8]; uint8_t sr[4];
    uint8_t busy = fpga_rd8(FR_PING_BUSY);
    while (1) {
        fpga_read(FR_PING_RES, r, 8);                    /* {COUNT8, 0, SEQ16}, RTT32 */
        if (r[0] == 0) break;
        {
            uint32_t rtt = be32(&r[4]);
            job.ping_recv++; job.rtt_sum += rtt;
            if (rtt < job.rtt_min) job.rtt_min = rtt;
            if (rtt > job.rtt_max) job.rtt_max = rtt;
        }
        fpga_wr8(FR_PING_POP, 1);
    }
    fpga_read(FR_PING_SENT, sr, 4);                      /* live progress for the UI */
    job.ping_sent = (uint32_t)((sr[0] << 8) | sr[1]) & 0x3FFu;
    job.packets = job.ping_sent;
    job.lost = job.ping_sent > job.ping_recv ? job.ping_sent - job.ping_recv : 0u;
    if (!busy) job_finish(JS_DONE, 0);
    else if (hal_ms() - ping_t0_ms > ping_limit_ms) {   /* engine never finished (FPGA reload, fault) */
        fpga_wr8(FR_PING_STOP, 1);
        job_finish(JS_FAILED, IPERF3_FAIL_TIMEOUT);
    }
}

static void poll_iperf_slots(const slot_status_t st[NSLOTS])
{
    static uint8_t buf[64];
    unsigned s;
    for (s = SLOT_IPERF_CTRL; s <= SLOT_IPERF_DATA; s++) {
        uint8_t f = st[s].flags;
        size_t n = st[s].rx_avail;
        if (f & TCP_F_CONN) {
            uint32_t pip, snd, rcv; uint16_t pp, lp, wnd, mss; uint8_t pws, ours;
            netif_select(s, &pip, &pp, &lp, &snd, &rcv, &wnd, &pws, &mss, &ours);
            if (s == SLOT_IPERF_CTRL) {
                if (ic.st == S_CLI_CONNECTING) iperf3_on_ctrl_connected(&ic);
                else if (jobs_busy() || iperf3_busy(&ic)) {
                    /* ACCESS_DENIED, like a busy stock server. Any running job, not only a
                     * ping: job_begin below would otherwise wipe it. test_jobs.c G5 */
                    iperf3_on_ctrl_accept(&ic, pip, 1);
                    (void)netif_cmd(s, TCP_CMD_CLOSE);
                } else {
                    job_begin(JK_IPERF_SERVER, pip, 0);
                    job.peer_port = pp;
                    iperf3_on_ctrl_accept(&ic, pip, 0);
                }
            } else {
                if (ic.role == IPERF3_ROLE_CLIENT && iperf3_busy(&ic)) iperf3_on_data_connected(&ic);
                else {
                    iperf3_on_data_accept(&ic, pip);
                    if (ic.st != S_SRV_DATA_COOKIE) (void)netif_cmd(s, TCP_CMD_ABORT);   /* unexpected */
                    else data_open = 1;
                }
            }
        }
        if (s == SLOT_IPERF_DATA && (f & (TCP_F_RST | TCP_F_TIMEOUT | TCP_F_CLOSED))) data_open = 0;
        while (n) {                                      /* control bytes / data cookie */
            size_t k = n > sizeof buf ? sizeof buf : n;
            netif_rx(s, buf, k);
            if (s == SLOT_IPERF_CTRL) iperf3_on_ctrl_bytes(&ic, buf, k);
            else iperf3_on_data_bytes(&ic, buf, k);
            n -= k;
        }
        if ((f & (TCP_F_FIN | TCP_F_RST | TCP_F_TIMEOUT | TCP_F_CLOSED)) && s == SLOT_IPERF_CTRL)
            iperf3_on_ctrl_closed(&ic);                  /* no-op once the job has finished */
        if (st[s].state == TCP_ST_CLOSE_WAIT) (void)netif_cmd(s, TCP_CMD_CLOSE);
        if (f) (void)netif_cmd(s, TCP_CMD_ACKEV);        /* after acting on every bit */
    }
}

void jobs_poll(const slot_status_t st[NSLOTS])
{
    poll_iperf_slots(st);
    iperf3_poll(&ic);
    if (job.kind == JK_PING && job.state == JS_RUNNING) poll_ping();
    /* 1 s interval samples of the running throughput job (LOG-01 interval detail) */
    if (fp_armed && job.state == JS_RUNNING && hal_ms() - last_sample_ms >= 1000u && job.nsamples < 0xFFFFu) {
        uint64_t v = fpga_rd64(job.reverse ? FR_FP_TX_PAY : FR_FP_RX_PAY);
        last_sample_ms += 1000u;
        job.s_ring[job.nsamples % CKPT_SAMPLES] = (uint32_t)v - last_sample_bytes;   /* modulo 2^32: v passes 4 GB after ~36 s */
        job.nsamples++;
        last_sample_bytes = (uint32_t)v;
        job.bytes = v;                                   /* live total; h_fast_read sets the final value */
        if (job.nsamples - job.ckpt_samples >= CKPT_SAMPLES) checkpoint(0);   /* every 10 samples */
    }
    /* jobs without samples (ping, iperf3 before the fast path is armed): every 10 s by time */
    if (job.state == JS_RUNNING && !fp_armed && hal_ms() - job.last_ckpt_ms >= CKPT_SAMPLES * 1000u)
        checkpoint(0);
}

/* ------------------------------------------------------------------ JSON
 * Every document here must fit the HTTP body area (RESP_MAX - BODY_OFF = 1176 bytes).
 * Numeric codes (kind, result, reason) are named in /api/meta. */
static const char *kind_name(uint8_t k)
{ return k == JK_PING ? "ping" : k == JK_IPERF_SERVER ? "iperf3-server" : k == JK_IPERF_CLIENT ? "iperf3-client" : "none"; }
static const char *state_name(uint8_t s)
{ static const char *const n[] = { "idle", "starting", "running", "done", "failed", "cancelled", "interrupted" }; return n[s < 7 ? s : 0]; }

/* current job, embedded in /api/s every second: <= ~260 bytes */
void jobs_render_current(jw_t *w)
{
    jw_obj(w);
    jw_key(w, "id"); jw_u64(w, job.id);
    jw_key(w, "kind"); jw_str(w, kind_name(job.kind));
    jw_key(w, "state"); jw_str(w, state_name(job.state));
    if (job.kind != JK_NONE) {
        jw_key(w, "peer"); jw_ip(w, job.peer_ip);
        jw_key(w, "dir"); jw_str(w, job.kind == JK_PING ? "board->peer" : job.reverse ? "board->peer" : "peer->board");
        jw_key(w, "proto"); jw_str(w, job.kind == JK_PING ? "icmp" : job.udp ? "udp" : "tcp");
        jw_key(w, "init"); jw_u64(w, job.initiator);
        jw_key(w, "elapsed_ms"); jw_u64(w, ((job.state >= JS_DONE ? job.end_mono : board_us()) - job.start_mono) / 1000u);
        jw_key(w, "bytes"); jw_u64(w, job.bytes);   /* live: updated by the 1 s interval sampler */
        if (job.kind == JK_PING) {
            jw_key(w, "count"); jw_u64(w, job.ping_count);
            jw_key(w, "sent"); jw_u64(w, job.ping_sent);
            jw_key(w, "recv"); jw_u64(w, job.ping_recv);
            jw_key(w, "rtt_min_us"); if (job.ping_recv) jw_u64(w, job.rtt_min); else jw_raw(w, "null");
            jw_key(w, "rtt_max_us"); if (job.ping_recv) jw_u64(w, job.rtt_max); else jw_raw(w, "null");
        } else {
            jw_key(w, "time_s"); jw_u64(w, job.time_s);
            if (job.nsamples) {                      /* last completed 1 s interval */
                jw_key(w, "ivl_n"); jw_u64(w, job.nsamples);
                jw_key(w, "ivl_b"); jw_u64(w, job.s_ring[(job.nsamples - 1u) % CKPT_SAMPLES]);
            }
            if (job.state >= JS_DONE) {
                jw_key(w, "lost"); jw_u64(w, job.lost); jw_key(w, "pk"); jw_u64(w, job.packets);
                jw_key(w, "jit_q16"); jw_u64(w, job.jitter_q16); jw_key(w, "retx"); jw_u64(w, job.retx);
            }
        }
        jw_key(w, "reason"); jw_i64(w, job.reason);
    }
    jw_end(w);
}

static int read_sum(uint32_t seq, jsum_t *s) { return jrec_read_sum(&jr_sum, seq, s, store_page); }

static void utc_or_null(jw_t *w, uint8_t valid, int64_t v) { if (valid) jw_i64(w, v); else jw_raw(w, "null"); }

/* one row per summary, columns = /api/meta "journal_cols"; a row is <= ~260 bytes */
uint32_t jobs_render_journal(jw_t *w, uint32_t before, unsigned n)
{
    jsum_t s;
    uint32_t seq = (before == 0 || before > jr_sum.next_seq) ? jr_sum.next_seq : before;
    unsigned got = 0;
    jw_arr(w);
    while (got < n && seq > 1 && (jr_sum.next_seq - seq) <= JSUM_SECTORS * 16u && w->cap - w->n > 300u) {
        seq--;
        if (read_sum(seq, &s)) continue;
        jw_sep(w); jw_arr(w);
        jw_sep(w); jw_u64(w, seq);          jw_sep(w); jw_u64(w, s.job_id);    jw_sep(w); jw_u64(w, s.boot_id);
        jw_sep(w); jw_u64(w, s.kind);       jw_sep(w); jw_u64(w, s.result);    jw_sep(w); jw_i64(w, s.reason);
        jw_sep(w); jw_u64(w, s.initiator);  jw_sep(w); jw_ip(w, s.peer_ip);    jw_sep(w); jw_u64(w, s.proto);
        jw_sep(w); jw_u64(w, s.dir);
        jw_sep(w); utc_or_null(w, s.utc_valid, s.start_utc);
        jw_sep(w); jw_u64(w, s.utc_valid);  jw_sep(w); jw_u64(w, s.end_mono - s.start_mono);
        jw_sep(w); jw_u64(w, s.time_s);     jw_sep(w); jw_u64(w, s.len);       jw_sep(w); jw_u64(w, s.bitrate);
        jw_sep(w); jw_u64(w, s.bytes);      jw_sep(w); jw_u64(w, s.packets);   jw_sep(w); jw_u64(w, s.lost);
        jw_sep(w); jw_u64(w, s.ooo);        jw_sep(w); jw_u64(w, s.jitter_q16); jw_sep(w); jw_u64(w, s.retx);
        jw_sep(w); jw_u64(w, s.rtt_min);    jw_sep(w); jw_u64(w, s.rtt_mean);  jw_sep(w); jw_u64(w, s.rtt_max);
        jw_sep(w); jw_u64(w, s.nsamples);
        jw_arr_end(w);
        got++;
    }
    jw_arr_end(w);
    return seq;
}

/* /api/journal/rec?seq=N: everything LOG-01 records for one job, <= ~800 bytes */
int jobs_render_journal_rec(jw_t *w, uint32_t seq)
{
    jsum_t s; unsigned i; int intr;
    if (read_sum(seq, &s)) return -1;
    intr = s.result + JS_DONE == JS_INTERRUPTED;           /* rebuilt from a checkpoint at boot */
    jw_obj(w);
    jw_key(w, "seq"); jw_u64(w, seq); jw_key(w, "id"); jw_u64(w, s.job_id); jw_key(w, "boot"); jw_u64(w, s.boot_id);
    jw_key(w, "fpga_build"); jw_hex32(w, s.fpga_build); jw_key(w, "mcu_build"); jw_hex32(w, s.mcu_build);
    jw_key(w, "kind"); jw_str(w, kind_name(s.kind));
    jw_key(w, "result"); jw_str(w, state_name((uint8_t)(s.result + JS_DONE)));
    jw_key(w, "reason"); jw_i64(w, s.reason); jw_key(w, "initiator"); jw_u64(w, s.initiator);
    jw_key(w, "local"); if (intr) jw_raw(w, "null"); else jw_ip(w, s.local_ip);   /* not known for a rebuilt summary */
    jw_key(w, "local_port"); jw_u64(w, s.local_port);
    jw_key(w, "peer"); jw_ip(w, s.peer_ip); jw_key(w, "peer_port"); jw_u64(w, s.peer_port);
    jw_key(w, "proto"); jw_u64(w, s.proto); jw_key(w, "board_sends"); jw_u64(w, s.dir);
    jw_key(w, "start_utc_us"); utc_or_null(w, s.utc_valid, s.start_utc);
    jw_key(w, "end_utc_us"); utc_or_null(w, s.utc_valid, s.end_utc);
    jw_key(w, "utc_valid"); jw_u64(w, s.utc_valid);
    jw_key(w, "start_mono_us"); jw_u64(w, s.start_mono); jw_key(w, "end_mono_us"); jw_u64(w, s.end_mono);
    jw_key(w, "time_s"); jw_u64(w, s.time_s); jw_key(w, "len"); jw_u64(w, s.len); jw_key(w, "bitrate"); jw_u64(w, s.bitrate);
    jw_key(w, "bytes"); jw_u64(w, s.bytes); jw_key(w, "packets"); jw_u64(w, s.packets);
    jw_key(w, "lost"); jw_u64(w, s.lost); jw_key(w, "ooo"); jw_u64(w, s.ooo);
    jw_key(w, "jit_q16"); jw_u64(w, s.jitter_q16); jw_key(w, "retx"); jw_u64(w, s.retx);
    jw_key(w, "ping_sent"); jw_u64(w, s.ping_sent); jw_key(w, "ping_recv"); jw_u64(w, s.ping_recv);
    jw_key(w, "rtt_us"); jw_arr(w);
    jw_sep(w); jw_u64(w, s.rtt_min); jw_sep(w); jw_u64(w, s.rtt_mean); jw_sep(w); jw_u64(w, s.rtt_max);
    jw_arr_end(w);
    jw_key(w, "link_speed"); if (intr) jw_raw(w, "null"); else jw_u64(w, s.link_speed);
    jw_key(w, "duplex"); if (intr) jw_raw(w, "null"); else jw_u64(w, s.duplex);
    jw_key(w, "ctr_before"); jw_arr(w); for (i = 0; i < 6; i++) { jw_sep(w); jw_u64(w, s.ctr_before[i]); } jw_arr_end(w);
    jw_key(w, "ctr_after");
    if (intr) jw_raw(w, "null");                         /* the job never ended: no after-counters */
    else { jw_arr(w); for (i = 0; i < 6; i++) { jw_sep(w); jw_u64(w, s.ctr_after[i]); } jw_arr_end(w); }
    jw_key(w, "nsamples"); jw_u64(w, s.nsamples);
    s.peer_version[sizeof s.peer_version - 1] = 0;
    jw_key(w, "peer_version"); jw_str(w, s.peer_version);
    jw_end(w);
    return 0;
}

/* /api/journal/ivl?seq=N&from=K: 1 s samples K+1 .. K+40 as [[t_s, bytes], ...] (<= ~750 B),
 * read from the job's CHECKPOINT records by jrec_samples(). "next" pages on; complete is
 * false when the ring has overwritten samples or a checkpoint append failed. */
int jobs_render_journal_ivl(jw_t *w, uint32_t seq, uint32_t from)
{
    static uint16_t t[40]; static uint32_t b[40];          /* static: the request stack is small */
    jsum_t s; unsigned n, i; int complete; uint32_t end;
    if (read_sum(seq, &s)) return -1;
    n = jrec_samples(&jr_det, &s, from, 40u, t, b, &complete, store_page);
    end = from + 40u; if (end > s.nsamples) end = s.nsamples;
    jw_obj(w);
    jw_key(w, "seq"); jw_u64(w, seq); jw_key(w, "id"); jw_u64(w, s.job_id);
    jw_key(w, "n"); jw_u64(w, s.nsamples); jw_key(w, "from"); jw_u64(w, from);
    jw_key(w, "s"); jw_arr(w);
    for (i = 0; i < n; i++) { jw_sep(w); jw_arr(w); jw_sep(w); jw_u64(w, t[i]); jw_sep(w); jw_u64(w, b[i]); jw_arr_end(w); }
    jw_arr_end(w);
    jw_key(w, "next"); if (end < s.nsamples) jw_u64(w, end); else jw_raw(w, "null");
    jw_key(w, "complete"); jw_raw(w, complete ? "true" : "false");
    jw_end(w);
    return 0;
}
void jobs_journal_occ(uint32_t o[4])
{
    o[0] = jr_sum.valid_records; o[1] = jr_sum.crc_errors_at_mount;
    o[2] = jr_det.valid_records; o[3] = jr_det.crc_errors_at_mount;
}
void jobs_render_journal_info(jw_t *w)
{
    jw_obj(w);
    jw_key(w, "summary_slots"); jw_u64(w, JSUM_SECTORS * 16u);
    jw_key(w, "summary_retained_min"); jw_u64(w, (JSUM_SECTORS - 2u) * 16u);   /* head sector empty + erased sector ahead */
    jw_key(w, "summary_retained_max"); jw_u64(w, (JSUM_SECTORS - 1u) * 16u - 1u);
    jw_key(w, "summary_basis"); jw_str(w, "records, including one BOOT record per power-up");
    jw_key(w, "detail_records"); jw_u64(w, JDET_SECTORS * 16u);
    jw_key(w, "detail_jobs_min"); jw_u64(w, (JDET_SECTORS - 2u) * 16u / 4u);   /* a 30 s job: start + 3 checkpoints */
    jw_key(w, "detail_basis"); jw_str(w, "30 s throughput jobs; checkpoint at start and every 10 s");
    jw_key(w, "policy"); jw_str(w, "oldest overwritten first; detail ring separate so it never evicts summaries");
    jw_key(w, "valid_records"); jw_u64(w, jr_sum.valid_records);
    jw_key(w, "crc_errors_at_mount"); jw_u64(w, jr_sum.crc_errors_at_mount);
    jw_key(w, "next_seq"); jw_u64(w, jr_sum.next_seq);
    jw_key(w, "max_tail_loss"); jw_str(w, "the last <= 10 s of a running job: it is checkpointed at start and every 10 s, and rebuilt as interrupted at the next boot");
    jw_end(w);
}
