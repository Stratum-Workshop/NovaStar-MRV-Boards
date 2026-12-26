/* Host test of pico_jtag/jtag_extra.inc (bridge-6.1) against an IEEE 1149.1 TAP model.
 * The Pico SDK calls are stubbed: gpio_put(TCK) edges drive the model, which records the
 * state of every rising edge and the TDI bits it shifted in each DR/IR shift.
 *   gcc -std=c99 -Wall -Wextra -o test_jtag_extra.exe test_jtag_extra.c && test_jtag_extra.exe
 * Checks: scans without "P" end in IDLE exactly as the verified bridge-6.0; "P" ends in
 * IRPAUSE/DRPAUSE; consecutive DR scans from DRPAUSE pass DREXIT2 -> DRSHIFT with no CAPTURE or
 * UPDATE in between (one continuous LSC_BITSTREAM_BURST register shift); parser rejects junk. */
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdarg.h>

/* ---- output capture ---- */
static char out_buf[8192];
static int t_puts(const char *s) { snprintf(out_buf, sizeof out_buf, "%s\n", s); return 0; }
static int t_printf(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(out_buf, sizeof out_buf, f, a); va_end(a); return 0; }
#define puts t_puts
#define printf t_printf

/* ---- TAP model behind the stubbed GPIO ---- */
enum { M_RESET, M_IDLE, M_DRSEL, M_DRCAP, M_DRSHIFT, M_DREX1, M_DRPAUSE, M_DREX2, M_DRUPD,
       M_IRSEL, M_IRCAP, M_IRSHIFT, M_IREX1, M_IRPAUSE, M_IREX2, M_IRUPD };
static const uint8_t m_next[16][2] = {
 {M_IDLE,M_RESET},{M_IDLE,M_DRSEL},{M_DRCAP,M_IRSEL},{M_DRSHIFT,M_DREX1},{M_DRSHIFT,M_DREX1},
 {M_DRPAUSE,M_DRUPD},{M_DRPAUSE,M_DREX2},{M_DRSHIFT,M_DRUPD},{M_IDLE,M_DRSEL},{M_IRCAP,M_RESET},
 {M_IRSHIFT,M_IREX1},{M_IRSHIFT,M_IREX1},{M_IRPAUSE,M_IRUPD},{M_IRPAUSE,M_IREX2},{M_IRSHIFT,M_IRUPD},
 {M_IDLE,M_DRSEL}};
static unsigned m_state = M_RESET, pin_tck, pin_tms, pin_tdi;
static unsigned trace[200000], ntrace;           /* state at each rising edge */
static uint8_t dr_bits[1 << 16], ir_bits[64];    /* TDI shifted in DRSHIFT / IRSHIFT */
static unsigned ndr, nir, dr_captures, dr_updates, ir_updates;
static uint32_t ir_reg;
static void m_reset_log(void) { ntrace = ndr = nir = dr_captures = dr_updates = ir_updates = 0; }
static void m_rise(void) {
    if (ntrace < sizeof trace / sizeof trace[0]) trace[ntrace++] = m_state;
    if (m_state == M_DRSHIFT && ndr < sizeof dr_bits) dr_bits[ndr++] = (uint8_t)pin_tdi;
    if (m_state == M_IRSHIFT && nir < sizeof ir_bits) { ir_bits[nir] = (uint8_t)pin_tdi; ir_reg |= (uint32_t)pin_tdi << nir; nir++; }
    if (m_state == M_DRCAP) dr_captures++;
    if (m_state == M_DRUPD) dr_updates++;
    if (m_state == M_IRUPD) ir_updates++;
    m_state = m_next[m_state][pin_tms & 1];
}

/* ---- Pico SDK stubs ---- */
#define GPIO_DRIVE_STRENGTH_2MA 0
#define GPIO_SLEW_RATE_SLOW 0
static const int clk_sys = 0;
static void gpio_put(unsigned p, unsigned v) {
    if (p == 19) { if (v && !pin_tck) m_rise(); pin_tck = v; }
    else if (p == 20) pin_tms = v; else if (p == 21) pin_tdi = v;
}
static unsigned gpio_get(unsigned p) { (void)p; return 0; }
static uint32_t gpio_get_all(void) { return 0; }
static void gpio_init_mask(uint32_t m) { (void)m; }
static void gpio_set_dir_in_masked(uint32_t m) { (void)m; }
static void gpio_set_dir_out_masked(uint32_t m) { (void)m; }
static void gpio_disable_pulls(unsigned p) { (void)p; }
static void gpio_set_drive_strength(unsigned p, int s) { (void)p; (void)s; }
static void gpio_set_slew_rate(unsigned p, int s) { (void)p; (void)s; }
static void busy_wait_at_least_cycles(uint32_t c) { (void)c; }
static void busy_wait_us_32(uint32_t u) { (void)u; }
static uint64_t now_us;
static uint64_t time_us_64(void) { return now_us += 1; }
static unsigned long clock_get_hz(int c) { (void)c; return 125000000ul; }

#include "../jtag_extra.inc"

/* ---- test helpers ---- */
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); fprintf(stderr, "FAIL line %d: ", __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
static void run(const char *cmd) { out_buf[0] = 0; jt_command(cmd); }
static bool out_has(const char *s) { return strstr(out_buf, s) != NULL; }
static bool bits_eq(const uint8_t *bits, unsigned n, const char *hex) {   /* hex MSB first, bits LSB first */
    size_t d = strlen(hex);
    for (unsigned i = 0; i < n; i++) {
        unsigned nib = (unsigned)(i / 4 < d ? jt_nibble(hex[d - 1 - i / 4]) : 0);
        if (bits[i] != ((nib >> (i & 3)) & 1)) return false;
    }
    return true;
}
static bool trace_has(unsigned from, unsigned state) { for (unsigned i = from; i < ntrace; i++) if (trace[i] == state) return true; return false; }

int main(void) {
    /* 1. bridge-6.0 behaviour: scan ends in IDLE, through DRUPDATE */
    m_reset_log(); run(" D 8 a5");
    CHECK(out_has("\"state\":\"IDLE\"") && m_state == M_IDLE, "D without P must end IDLE: %s", out_buf);
    CHECK(ndr == 8 && bits_eq(dr_bits, 8, "a5"), "D 8 a5 shifted %u bits", ndr);
    CHECK(dr_captures == 1 && dr_updates == 1, "D: capture %u update %u", dr_captures, dr_updates);

    /* 2. IR scan ending in IRPAUSE (no IR update yet) */
    m_reset_log(); ir_reg = 0; run(" I 8 7a P");
    CHECK(out_has("\"state\":\"IRPAUSE\"") && m_state == M_IRPAUSE, "I ... P must end IRPAUSE: %s", out_buf);
    CHECK(nir == 8 && ir_reg == 0x7a && ir_updates == 0, "IR 0x7a: %u bits reg %02x upd %u", nir, ir_reg, ir_updates);

    /* 3. burst: first DR from IRPAUSE (IR updated once, one DR capture), then DR -> DRPAUSE */
    m_reset_log(); run(" D 96 000000dcffffcdbdffffffff P");
    CHECK(m_state == M_DRPAUSE && out_has("\"state\":\"DRPAUSE\""), "first burst scan must end DRPAUSE: %s", out_buf);
    CHECK(ir_updates == 1 && dr_captures == 1 && dr_updates == 0, "first burst: irupd %u cap %u upd %u", ir_updates, dr_captures, dr_updates);
    /* 4. continuation scans: DRPAUSE -> DREXIT2 -> DRSHIFT only */
    unsigned mark = ntrace;
    run(" D 64 0123456789abcdef P");
    static char row[700];                       /* 2376 bits = 594 hex digits, "f0" per byte */
    strcpy(row, "D 2376 "); for (unsigned i = 0; i < 297; i++) strcat(row, "f0"); strcat(row, " P");
    CHECK(strlen(row) < 1400, "row command exceeds the bridge's 1400-byte buffer");
    run(row);
    CHECK(m_state == M_DRPAUSE, "2376-bit continuation must end DRPAUSE: %s", out_buf);
    CHECK(dr_captures == 1 && dr_updates == 0, "continuation: cap %u upd %u (must stay 1/0)", dr_captures, dr_updates);
    CHECK(!trace_has(mark, M_IDLE) && !trace_has(mark, M_DRSEL) && !trace_has(mark, M_DRCAP) && !trace_has(mark, M_DRUPD),
          "continuation left the DR shift loop");
    CHECK(ndr == 96 + 64 + 2376, "burst shifted %u bits", ndr);
    CHECK(bits_eq(dr_bits, 96, "000000dcffffcdbdffffffff") && bits_eq(dr_bits + 96, 64, "0123456789abcdef"),
          "burst bits differ from the scan data");
    bool alt = true; for (unsigned i = 0; i < 2376; i++) alt &= dr_bits[160 + i] == ((i & 7) >= 4);
    CHECK(alt, "2376-bit row bits differ");
    /* each continuation costs exactly 2 TCK outside DRSHIFT (DREXIT2, then into DRSHIFT) plus
       the exit to DRPAUSE (DREXIT1 -> DRPAUSE) */
    unsigned extra = 0; for (unsigned i = mark; i < ntrace; i++) if (trace[i] != M_DRSHIFT) extra++;
    CHECK(extra == 2 * 3, "overhead edges outside DRSHIFT: %u (expected 6)", extra);

    /* 5. RUNTEST from DRPAUSE goes through DRUPDATE to IDLE (end of burst) */
    m_reset_log(); run(" R 100 0");
    CHECK(dr_updates == 1 && m_state == M_IDLE, "R from DRPAUSE: upd %u state %u", dr_updates, m_state);

    /* 6. parser */
    run(" D 8 a5 X");  CHECK(out_has("jtag_scan_end_state"), "junk end token: %s", out_buf);
    run(" D 8 a5 PP"); CHECK(out_has("jtag_scan_end_state"), "PP: %s", out_buf);
    run(" D 8 1a5");   CHECK(out_has("jtag_scan_hex_length"), "too many digits: %s", out_buf);
    run(" D 8 a5   ");  CHECK(out_has("\"state\":\"IDLE\""), "trailing blanks: %s", out_buf);
    run(" D 8 a5 P  "); CHECK(out_has("\"state\":\"DRPAUSE\""), "P with trailing blanks: %s", out_buf);
    run(" D 8 g5");    CHECK(out_has("jtag_scan_hex\""), "bad hex: %s", out_buf);
    run(" D 4097 0");  CHECK(out_has("jtag_scan_bits"), "4097 bits: %s", out_buf);
    run(" S IDLE");    CHECK(out_has("\"state\":\"IDLE\""), "S IDLE: %s", out_buf);

    fprintf(stderr, fails ? "test_jtag_extra: %d FAILED\n" : "test_jtag_extra: all passed\n", fails);
    return fails != 0;
}
