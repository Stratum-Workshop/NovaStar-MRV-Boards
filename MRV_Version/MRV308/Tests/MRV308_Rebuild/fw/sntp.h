/* MRV308_Rebuild - SNTP client core (TIME-01..04). Portable C99.
 * STATUS: written offline 2026-12-03, not compiled, not tested.
 *
 * Time model: the FPGA provides a monotonic 48-bit microsecond counter
 * (UPTIME_US). Wall time is never stored as a running clock; it is
 *     utc_us = mono_us + base_us
 * where base_us is set from validated NTP samples. A correction therefore never
 * changes monotonic time (TIME-03), and every journal entry carries mono_us and
 * boot ID even when utc is invalid.
 */
#ifndef SNTP_H
#define SNTP_H
#include <stdint.h>
#include <stddef.h>

#define SNTP_PKT_LEN 48
#define NTP_UNIX_OFFSET 2208988800LL      /* seconds 1900-01-01 -> 1970-01-01 */

typedef enum {
    SNTP_UNSYNCED = 0,   /* never synchronised since boot: wall time invalid */
    SNTP_SYNCED,         /* last good sample within 3 poll intervals */
    SNTP_HOLDOVER,       /* last good sample older, but within SNTP_HOLDOVER_MAX_S */
    SNTP_STALE,          /* older than that: wall time shown as invalid */
    SNTP_DENIED          /* server sent KoD DENY/RSTR: stopped for this server; sntp_status
                            still returns the time of an earlier sync as holdover */
} sntp_state_t;

typedef enum {
    SNTP_OK = 0,
    SNTP_E_SHORT, SNTP_E_SOURCE, SNTP_E_MODE, SNTP_E_VERSION, SNTP_E_LEAP_ALARM,
    SNTP_E_STRATUM, SNTP_E_ORIGIN, SNTP_E_ZERO_TX, SNTP_E_DELAY, SNTP_E_KOD_RATE, SNTP_E_KOD_DENY
} sntp_err_t;

#define SNTP_POLL_S            64
#define SNTP_POLL_MAX_S        1024
#define SNTP_RETRY_MIN_S       2
#define SNTP_TIMEOUT_MS        2000
#define SNTP_MAX_DELAY_US      1000000    /* reject samples with RTT > 1 s */
#define SNTP_HOLDOVER_MAX_S    86400
#define SNTP_DRIFT_PPM         100        /* assumed worst-case oscillator error; replace with measured */

typedef struct {
    /* configuration */
    uint32_t server_ip;                  /* from config, else DHCP option 42 */
    /* request in flight */
    uint8_t  in_flight;
    uint64_t nonce;                      /* random transmit timestamp, checked as origin */
    uint64_t t1_mono_us;
    /* schedule */
    uint64_t next_mono_us;
    uint32_t interval_s;
    /* result */
    sntp_state_t state;
    int64_t  base_us;                    /* utc_us = mono_us + base_us */
    uint64_t last_sync_mono_us;
    uint32_t last_delay_us;
    uint32_t base_uncert_us;             /* at last sync: delay/2 + root delay/2 + root dispersion */
    int64_t  last_step_us;               /* correction applied by the last sample */
    uint8_t  stratum;
    sntp_err_t last_err;
    uint32_t good, bad, timeouts;
} sntp_t;

void       sntp_init(sntp_t *s, uint32_t server_ip, uint64_t now_mono_us);
/* Returns 1 and fills pkt when a request should be sent now. random64 seeds the nonce. */
int        sntp_poll(sntp_t *s, uint64_t now_mono_us, uint64_t random64, uint8_t pkt[SNTP_PKT_LEN]);
/* Process a datagram received on the client port. src_port must be 123. */
sntp_err_t sntp_receive(sntp_t *s, const uint8_t *p, size_t n, uint32_t src_ip, uint16_t src_port,
                        uint64_t t4_mono_us);
/* Current state with holdover/stale aging applied. */
sntp_state_t sntp_status(const sntp_t *s, uint64_t now_mono_us, int64_t *utc_us, uint32_t *uncert_us);

/* Conversion helpers (exported for unit tests, TIME-04 era handling) */
int64_t    ntp64_to_unix_us(uint64_t ntp);       /* RFC 4330 §3 era pivot */
uint64_t   unix_us_to_ntp64(int64_t unix_us);

#endif
