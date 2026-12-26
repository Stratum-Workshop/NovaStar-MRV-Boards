/* MRV308_Rebuild - iperf3 control protocol (TEST-02/03/04), GD32 side.
 *
 * STATUS: written offline 2026-12-03, not compiled, not tested.
 *
 * Hardware-independent: the control connection bytes, the fast path and the
 * clock are reached only through iperf3_hooks_t, so this file can be unit
 * tested on a PC against a stock iperf3 binary with a socket shim.
 *
 * Protocol constants below come from esnet/iperf src/iperf_api.h and
 * src/iperf.h as remembered while writing; each is marked VERIFY and must be
 * checked against the source of the pinned client version before acceptance.
 */
#ifndef IPERF3_CTRL_H
#define IPERF3_CTRL_H

#include <stdint.h>
#include <stddef.h>

/* ---- protocol constants (VERIFY against pinned iperf3 source) ---- */
#define IPERF3_TEST_START        1
#define IPERF3_TEST_RUNNING      2
#define IPERF3_TEST_END          4
#define IPERF3_PARAM_EXCHANGE    9
#define IPERF3_CREATE_STREAMS   10
#define IPERF3_SERVER_TERMINATE 11
#define IPERF3_CLIENT_TERMINATE 12
#define IPERF3_EXCHANGE_RESULTS 13
#define IPERF3_DISPLAY_RESULTS  14
#define IPERF3_IPERF_START      15
#define IPERF3_IPERF_DONE       16
#define IPERF3_ACCESS_DENIED    (-1)
#define IPERF3_SERVER_ERROR     (-2)
#define IPERF3_COOKIE_SIZE      37        /* 36 chars + NUL */
#define IPERF3_DEFAULT_PORT     5201

/* Limits of this implementation (bounded resources, docs/01 §5.4) */
#define IPERF3_JSON_MAX         768       /* parameter / result JSON bytes (8 KiB SRAM budget;
                                             larger JSON is refused with SERVER_ERROR, not truncated) */
#define IPERF3_MAX_TIME_S       600
#define IPERF3_UDP_LEN_MIN      16
#define IPERF3_UDP_LEN_MAX      1472      /* no IP fragmentation */
#define IPERF3_STATE_TIMEOUT_MS 10000     /* each wait state */

typedef enum { IPERF3_ROLE_SERVER = 0, IPERF3_ROLE_CLIENT = 1 } iperf3_role_t;

typedef enum {                     /* fast-path modes, register FP MODE (docs/03 §2.8) */
    IPERF3_FP_TCP_SINK = 1, IPERF3_FP_TCP_SOURCE = 2,
    IPERF3_FP_UDP_SINK = 3, IPERF3_FP_UDP_SOURCE = 4
} iperf3_fp_mode_t;

typedef struct {
    uint8_t  udp;                  /* 0 TCP, 1 UDP */
    uint8_t  reverse;              /* client -R */
    uint8_t  udp_counters_64bit;
    uint32_t time_s;
    uint32_t len;                  /* UDP datagram payload / TCP block size */
    uint64_t bandwidth_bps;        /* UDP target, 0 = unlimited */
    uint32_t mss;                  /* 0 = default */
    char     client_version[24];   /* as sent by the client, may be empty */
} iperf3_params_t;

typedef struct {                   /* read from fast-path status registers */
    uint64_t payload_bytes;
    uint32_t packets;              /* UDP datagrams (sink: received) */
    uint32_t lost;                 /* UDP sink */
    uint32_t out_of_order;         /* UDP sink */
    uint32_t jitter_us_q16;        /* UDP sink, us * 65536 */
    uint32_t retransmits;          /* TCP source */
    uint64_t start_us, end_us;     /* board monotonic */
    uint8_t  stop_reason;          /* register STOP_REASON */
} iperf3_fp_result_t;

typedef enum {
    IPERF3_EV_JOB_START = 1,       /* params valid, job owns the fast path */
    IPERF3_EV_JOB_RUNNING,
    IPERF3_EV_JOB_DONE,            /* result valid */
    IPERF3_EV_JOB_FAILED,          /* reason in iperf3_ctx_t.fail_reason */
    IPERF3_EV_JOB_CANCELLED,
    IPERF3_EV_REFUSED_BUSY         /* a client was turned away (not a job) */
} iperf3_event_t;

typedef struct {
    void *user;
    /* control connection */
    int  (*ctrl_send)(void *user, const uint8_t *p, size_t n);   /* all-or-nothing; <0 = no room yet */
    void (*ctrl_close)(void *user);
    int  (*ctrl_connect)(void *user, uint32_t peer_ip, uint16_t port); /* client role */
    /* data connection / datagrams */
    int  (*data_connect)(void *user, uint32_t peer_ip, uint16_t port); /* client role, TCP */
    int  (*data_send)(void *user, const uint8_t *p, size_t n);   /* TCP slot 7 before fast path */
    int  (*udp_send)(void *user, uint32_t peer_ip, uint16_t peer_port, uint16_t local_port,
                     const uint8_t *p, size_t n);
    /* fast path */
    int  (*fast_arm)(void *user, iperf3_fp_mode_t mode, const iperf3_params_t *p,
                     uint32_t peer_ip, uint16_t peer_port, uint16_t local_port);
    void (*fast_stop)(void *user);
    void (*fast_read)(void *user, iperf3_fp_result_t *r);
    /* environment */
    uint32_t (*now_ms)(void *user);
    uint32_t (*random32)(void *user);
    uint8_t  (*cpu_busy_pct)(void *user);   /* measured GD32 busy %, reported as cpu_util (documented) */
    void (*event)(void *user, iperf3_event_t ev);
} iperf3_hooks_t;

typedef enum {
    S_IDLE = 0,
    /* server */
    S_SRV_COOKIE, S_SRV_PARAM_LEN, S_SRV_PARAM, S_SRV_WAIT_STREAM, S_SRV_DATA_COOKIE,
    S_RUNNING, S_SRV_RESULT_LEN, S_SRV_RESULT, S_SRV_WAIT_DONE,
    /* client */
    S_CLI_CONNECTING, S_CLI_WAIT_STATE, S_CLI_UDP_WAIT_REPLY, S_CLI_RESULT_LEN, S_CLI_RESULT,
    S_CLI_ERR_CODES,
    S_CLOSING
} iperf3_state_t;

typedef struct {
    iperf3_hooks_t  h;
    iperf3_role_t   role;
    iperf3_state_t  st;
    uint32_t        state_since_ms;
    uint32_t        run_start_ms;
    uint32_t        peer_ip;
    uint16_t        peer_data_port;     /* UDP: client's data port */
    uint16_t        local_port;
    uint8_t         cookie[IPERF3_COOKIE_SIZE];
    iperf3_params_t prm;
    iperf3_fp_result_t res;
    /* inbound accumulation */
    uint8_t         buf[IPERF3_JSON_MAX + 1];
    uint32_t        need;               /* bytes expected in the current read */
    uint32_t        have;
    /* peer results parsed from its JSON */
    uint64_t        peer_bytes;
    int32_t         peer_retransmits;
    int             fail_reason;        /* IPERF3_FAIL_* */
    uint8_t         fp_armed;
    uint8_t         phase;              /* client: last control message accepted in order
                                           (PARAM_EXCHANGE .. server results), iperf3_ctrl.c */
} iperf3_ctx_t;

enum {
    IPERF3_FAIL_NONE = 0, IPERF3_FAIL_TIMEOUT, IPERF3_FAIL_PROTOCOL, IPERF3_FAIL_UNSUPPORTED,
    IPERF3_FAIL_COOKIE, IPERF3_FAIL_PEER_CLOSED, IPERF3_FAIL_PEER_TERMINATED,
    IPERF3_FAIL_ACCESS_DENIED, IPERF3_FAIL_SERVER_ERROR, IPERF3_FAIL_FASTPATH, IPERF3_FAIL_LOCAL_CANCEL
};

void iperf3_init(iperf3_ctx_t *c, const iperf3_hooks_t *h);
int  iperf3_busy(const iperf3_ctx_t *c);

/* server role */
void iperf3_on_ctrl_accept(iperf3_ctx_t *c, uint32_t peer_ip, int other_job_running);
void iperf3_on_data_accept(iperf3_ctx_t *c, uint32_t peer_ip);
void iperf3_on_udp(iperf3_ctx_t *c, uint32_t peer_ip, uint16_t peer_port, uint16_t local_port,
                   const uint8_t *p, size_t n);

/* client role (TEST-04): start a test from the board against peer_ip:port */
int  iperf3_client_start(iperf3_ctx_t *c, uint32_t peer_ip, uint16_t port, const iperf3_params_t *p);
void iperf3_on_ctrl_connected(iperf3_ctx_t *c);
void iperf3_on_data_connected(iperf3_ctx_t *c);

/* both roles */
void iperf3_on_ctrl_bytes(iperf3_ctx_t *c, const uint8_t *p, size_t n);
void iperf3_on_data_bytes(iperf3_ctx_t *c, const uint8_t *p, size_t n);  /* before fast path only */
void iperf3_on_ctrl_closed(iperf3_ctx_t *c);
void iperf3_cancel(iperf3_ctx_t *c);                 /* UI stop / link down */
void iperf3_poll(iperf3_ctx_t *c);                   /* call every >= 10 ms */

#endif
