// MRV308_Rebuild - Pico RAM-only Flash writer ("writer-1.1"). STATUS: written offline
// 2026-12-03, not compiled, not run. Requirement R0 of docs/02 §5.
//
// Two targets, one at a time (a "session"):
//   x  external GD25Q32 (JEDEC c84016) bit-banged on GP1 SCK / GP3 MOSI / GP5 CS (PA15) /
//      GP7 MISO, the wiring the verified read-only flash_reader used. The GD32 is held in
//      reset (NRST, GP6 open drain) for the whole session, so its SPI pins are inputs.
//   m  GD32F330 internal Flash over SWD on GP10 SWDIO / GP11 SWCLK (verified wiring,
//      DPIDR 0x2BA01477). The core is caught at its reset vector (DEMCR.VC_CORERESET), so
//      no bootloader or application instruction runs while Flash is changed.
//
// Hard limits, compiled in; the host cannot widen them:
//   x  erase (4 KiB sector, 0x20) and program (page, 0x02) only inside 0x300000-0x3FFFFF.
//      The only opcodes that exist are 9F 05 35 03 06 04 20 02. There is no status-register
//      write, block/chip erase, protection, reset, suspend or OTP opcode. A session refuses
//      to start if the block-protection bits or CMP are set (they are never changed here).
//   m  erase (1 KiB page) and program (32-bit word) only inside 0x08000C00-0x0800FFFF.
//      The resident bootloader 0x08000000-0x08000BFF, the option bytes and FMC_OBKEY are
//      never written; FMC_CTL accepts only PG, PER, PER|START, LK and 0 (never MER, OBPG,
//      OBER, OBWEN). AIRCR is not writable here, so no software reset (SWRSTF would make
//      the factory bootloader restore the factory package) can be issued.
//   Every erase/program must also lie inside the window armed by 'A' for exactly one
//   operation. 'A' carries the CRC-32 the window must have at the end; 'F' recomputes it
//   from a full read-back, compares, locks the FMC and disarms. An arm expires after 600 s.
//   Programming refuses targets that are not erased where the result would differ from the
//   new data (no silent AND of old and new data), and every erase and program is read back.
//   Protocol: one text command per line; every command answers with zero or more
//   information lines (kind bus_check) and exactly one final line (a result kind or "error").
//
// SWD framing and timing are copied from the verified bridge-5.0 (ARM CMSIS-DAP SW_DP.c
// reference). FMC register layout and key values follow the GD32F3x0 User Manual: VERIFY
// against Rev3.2 §2 (FMC) before the first write; the R0 scratch test exercises them.
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "hardware/gpio.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"
#include <malloc.h>

#define VERSION "writer-1.1"   /* 1.1: MON-04 heartbeat (P0/P1), no change to the write paths */

#define P_SCK   1
#define P_MOSI  3
#define P_CS    5
#define P_NRST  6
#define P_MISO  7
#define P_DIO   10
#define P_CLK   11
#define SPI_PINS ((1u << P_SCK) | (1u << P_MOSI) | (1u << P_CS) | (1u << P_MISO))

/* ---- compiled-in limits ---- */
#define X_LO       0x300000u
#define X_HI       0x400000u
#define X_SIZE     0x400000u
#define X_SECTOR   4096u
#define X_PAGE     256u
#define X_JEDEC    0xC84016u
#define M_LO       0x08000C00u
#define M_HI       0x08010000u
#define M_PAGE     1024u
#define M_DPIDR    0x2BA01477u
#define M_FMC_PID  0x47384733u
#define ARM_LIFE_US 600000000ull

/* ---- GD32F3x0 FMC and Cortex-M4 debug registers (VERIFY FMC against the user manual) ---- */
#define FMC_KEY    0x40022004u
#define FMC_OBKEY  0x40022008u           /* listed only so nothing ever writes it */
#define FMC_STAT   0x4002200Cu
#define FMC_CTL    0x40022010u
#define FMC_ADDR   0x40022014u
#define FMC_OBSTAT 0x4002201Cu
#define FMC_PID    0x40022100u
#define STAT_BUSY  0x01u
#define STAT_PGERR 0x04u
#define STAT_WPERR 0x10u
#define STAT_ENDF  0x20u
#define CTL_PG     0x01u
#define CTL_PER    0x02u
#define CTL_START  0x40u
#define CTL_LK     0x80u
#define KEY1       0x45670123u
#define KEY2       0xCDEF89ABu
#define DHCSR      0xE000EDF0u
#define DEMCR      0xE000EDFCu
#define DBG_CTL0   0xE0042004u
#define S_HALT     0x00020000u
#define UID_BASE   0x1FFFF7ACu

enum { S_NONE = 0, S_X, S_M };
static int session = S_NONE;
static struct { bool on; char tgt; uint32_t lo, hi, crc; uint64_t t0; } arm;
static unsigned violations;              /* refused writes since boot, reported by '?' */
static uint8_t buf[X_SECTOR];

/* ================================================================== common */
static void nrst(bool low) { gpio_put(P_NRST, 0); gpio_set_dir(P_NRST, low ? GPIO_OUT : GPIO_IN); }
static bool nrst_is_low(void) { return gpio_get(P_NRST) == 0; }

static uint32_t crc32_update(uint32_t c, const uint8_t *p, uint32_t n)
{
    c = ~c;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
    return ~c;
}

static bool arm_alive(void)
{
    if (arm.on && time_us_64() - arm.t0 > ARM_LIFE_US) arm.on = false;
    return arm.on;
}
/* inside the armed window of target t; overflow-safe */
static bool in_arm(char t, uint32_t a, uint32_t n)
{
    return arm_alive() && arm.tgt == t && n && a >= arm.lo && a <= arm.hi && n <= arm.hi - a;
}
static bool x_range(uint32_t a, uint32_t n) { return n && a >= X_LO && a <= X_HI && n <= X_HI - a; }
static bool m_range(uint32_t a, uint32_t n) { return n && a >= M_LO && a <= M_HI && n <= M_HI - a; }

static void err(const char *e) { printf("{\"error\":\"%s\"}\n", e); }

/* ================================================================== external SPI Flash */
static void spi_release(void)
{
    gpio_put(P_CS, 1);
    gpio_set_dir_in_masked(SPI_PINS);
    for (unsigned i = 0; i < 30; i++) if (SPI_PINS & (1u << i)) gpio_disable_pulls(i);
}
static void spi_drive(void)
{
    gpio_put(P_CS, 1); gpio_set_dir(P_CS, GPIO_OUT);
    gpio_put(P_SCK, 0); gpio_set_dir(P_SCK, GPIO_OUT);
    gpio_put(P_MOSI, 0); gpio_set_dir(P_MOSI, GPIO_OUT);
    gpio_set_dir(P_MISO, GPIO_IN); gpio_disable_pulls(P_MISO);
}
static inline void cs_lo(void) { busy_wait_at_least_cycles(64); gpio_put(P_CS, 0); busy_wait_at_least_cycles(64); }
static inline void cs_hi(void) { busy_wait_at_least_cycles(64); gpio_put(P_CS, 1); busy_wait_at_least_cycles(128); }
static uint8_t xfer(uint8_t v)                         /* mode 0, ~2 MHz, as flash_reader */
{
    uint8_t in = 0;
    for (int b = 7; b >= 0; b--) {
        gpio_put(P_SCK, 0); gpio_put(P_MOSI, (v >> b) & 1); busy_wait_at_least_cycles(32);
        gpio_put(P_SCK, 1); busy_wait_at_least_cycles(32);
        in = (uint8_t)((in << 1) | gpio_get(P_MISO));
    }
    gpio_put(P_SCK, 0);
    return in;
}
static void addr24(uint32_t a) { xfer((uint8_t)(a >> 16)); xfer((uint8_t)(a >> 8)); xfer((uint8_t)a); }
static uint32_t jedec(void) { cs_lo(); xfer(0x9F); uint32_t v = (uint32_t)xfer(0xFF) << 16; v |= (uint32_t)xfer(0xFF) << 8; v |= xfer(0xFF); cs_hi(); return v; }
static uint8_t rdsr(uint8_t op) { cs_lo(); xfer(op); uint8_t v = xfer(0xFF); cs_hi(); return v; }   /* 05 SR1, 35 SR2 */
static void x_read(uint32_t a, uint8_t *d, uint32_t n) { cs_lo(); xfer(0x03); addr24(a); while (n--) *d++ = xfer(0xFF); cs_hi(); }
static bool wip_wait(uint32_t timeout_us)
{
    uint64_t t0 = time_us_64();
    do { if (!(rdsr(0x05) & 1)) return true; } while (time_us_64() - t0 < timeout_us);
    return false;
}
static bool wren(void) { cs_lo(); xfer(0x06); cs_hi(); return (rdsr(0x05) & 0x03) == 0x02; }
static void wrdi(void) { cs_lo(); xfer(0x04); cs_hi(); }

/* A line is "not driven by anyone else" if it follows both Pico pulls. */
static int line_follows(unsigned pin)
{
    gpio_set_dir(pin, GPIO_IN);
    gpio_set_pulls(pin, true, false); sleep_us(500); int up = gpio_get(pin);
    gpio_set_pulls(pin, false, true); sleep_us(500); int dn = gpio_get(pin);
    gpio_disable_pulls(pin);
    return (up ? 2 : 0) | (dn ? 1 : 0);                /* 2 = follows: up=1, dn=0 */
}

static bool x_checks_ok(void) { return session == S_X && nrst_is_low(); }

static void x_begin(void)
{
    session = S_NONE; arm.on = false;
    nrst(true); sleep_ms(10);
    if (!nrst_is_low()) { nrst(false); err("nrst_not_low"); return; }
    /* Bus contention check before the Pico drives anything. CS first (pulled up = flash
     * deselected), then SCK/MOSI/MISO with CS still undriven-high by pull-up. */
    spi_release();
    int cs = line_follows(P_CS);
    gpio_set_pulls(P_CS, true, false);
    int sck = line_follows(P_SCK), mosi = line_follows(P_MOSI), miso = line_follows(P_MISO);
    gpio_disable_pulls(P_CS);
    /* The Pico drives CS, SCK and MOSI only; MISO is an input here, so its level cannot cause
     * contention (it is reported, and the triple JEDEC read below proves the read path).
     * 2026-12-04 audit: cs=3 sck=0 mosi=3 miso=0 on the board, cause not isolated (an
     * external pull resistor and an active driver look the same to this test); see
     * docs/05 F0 for the bench measurement that must come first. */
    bool idle = cs == 2 && sck == 2 && mosi == 2;
    printf("{\"kind\":\"bus_check\",\"cs\":%d,\"sck\":%d,\"mosi\":%d,\"miso\":%d,\"idle\":%s,\"note\":\"2 = follows Pico pull-up and pull-down (undriven), 3 = held high, 0 = held low; MISO not required\"}\n",
           cs, sck, mosi, miso, idle ? "true" : "false");
    if (!idle) {
        spi_release();
        nrst(false);                       /* refused: let the GD32 run again (pin reset). It used
                                              to stay in reset until an explicit 'Z' (audit issue 6) */
        err("bus_driven_by_another_device");
        return;
    }
    spi_drive();
    uint32_t id[3]; for (int i = 0; i < 3; i++) id[i] = jedec();
    uint8_t sr1 = rdsr(0x05), sr2 = rdsr(0x35);
    /* SR1: b0 WIP b1 WEL b2-6 BP b7 SRP0; SR2: b0 SRP1 b1 QE b6 CMP (GD25Q32, VERIFY) */
    bool ok = id[0] == X_JEDEC && id[1] == X_JEDEC && id[2] == X_JEDEC && (sr1 & 0xFD) == 0 && (sr2 & 0x41) == 0;
    printf("{\"kind\":\"x_session\",\"jedec\":[\"%06lx\",\"%06lx\",\"%06lx\"],\"sr1\":\"%02x\",\"sr2\":\"%02x\",\"ok\":%s,\"writable\":\"0x%06x-0x%06x\"%s}\n",
           (unsigned long)id[0], (unsigned long)id[1], (unsigned long)id[2], sr1, sr2, ok ? "true" : "false", X_LO, X_HI - 1,
           ok ? "" : ",\"error\":\"flash_identity_or_protection\"");
    if (!ok) { spi_release(); nrst(false); return; }
    session = S_X;
}

static bool x_blank(uint32_t a, uint32_t n)
{
    while (n) {
        uint32_t k = n > X_PAGE ? X_PAGE : n;
        x_read(a, buf, k);
        for (uint32_t i = 0; i < k; i++) if (buf[i] != 0xFF) return false;
        a += k; n -= k;
    }
    return true;
}

static void x_erase(uint32_t a)
{
    if (!x_checks_ok()) { err("no_x_session_or_reset_released"); return; }
    if ((a % X_SECTOR) || !x_range(a, X_SECTOR) || !in_arm('x', a, X_SECTOR)) { violations++; err("x_erase_outside_armed_window"); return; }
    if (!wren()) { err("x_wren_failed"); return; }
    cs_lo(); xfer(0x20); addr24(a); cs_hi();
    bool done = wip_wait(3000000u);                     /* tSE max VERIFY (data sheet ~0.4 s) */
    bool blank = done && x_blank(a, X_SECTOR);
    if (!done) wrdi();
    printf("{\"kind\":\"x_erased\",\"addr\":\"%06lx\",\"done\":%s,\"blank\":%s}\n", (unsigned long)a, done ? "true" : "false", blank ? "true" : "false");
}

static void x_program(uint32_t a, const uint8_t *d, uint32_t n)
{
    if (!x_checks_ok()) { err("no_x_session_or_reset_released"); return; }
    if (!n || n > X_PAGE || (a % X_PAGE) + n > X_PAGE || !x_range(a, n) || !in_arm('x', a, n)) { violations++; err("x_program_outside_armed_window"); return; }
    uint8_t old[X_PAGE];
    x_read(a, old, n);
    for (uint32_t i = 0; i < n; i++) if ((old[i] & d[i]) != d[i]) { err("x_target_not_erased"); return; }
    if (!wren()) { err("x_wren_failed"); return; }
    cs_lo(); xfer(0x02); addr24(a); for (uint32_t i = 0; i < n; i++) xfer(d[i]); cs_hi();
    bool done = wip_wait(50000u);                       /* tPP max VERIFY */
    if (!done) wrdi();
    x_read(a, old, n);
    bool same = done && memcmp(old, d, n) == 0;
    printf("{\"kind\":\"x_programmed\",\"addr\":\"%06lx\",\"n\":%lu,\"verified\":%s}\n", (unsigned long)a, (unsigned long)n, same ? "true" : "false");
}

/* ================================================================== SWD (from bridge-5.0) */
static unsigned dio = P_DIO, clk = P_CLK, turn = 1;
static uint32_t delay_cycles = 62;
typedef struct { uint32_t data; unsigned ack, parity_ok; } Result;
static inline void delay_half(void) { busy_wait_at_least_cycles(delay_cycles); }
static inline void clock_cycle(void) { gpio_put(clk, 0); delay_half(); gpio_put(clk, 1); delay_half(); }
static inline void write_bit(unsigned b) { gpio_put(dio, b & 1); clock_cycle(); }
static inline unsigned read_bit(void) { gpio_put(clk, 0); delay_half(); unsigned v = gpio_get(dio); gpio_put(clk, 1); delay_half(); return v; }
static void bits(uint32_t v, unsigned n) { for (unsigned i = 0; i < n; i++) write_bit(v >> i); }
static void swd_release(void)
{
    gpio_set_dir(P_DIO, GPIO_IN); gpio_set_dir(P_CLK, GPIO_IN);
    gpio_disable_pulls(P_DIO); gpio_disable_pulls(P_CLK);
}
static void swd_configure(unsigned khz)
{
    swd_release();
    delay_cycles = clock_get_hz(clk_sys) / (2u * khz * 1000u); if (delay_cycles < 1) delay_cycles = 1;
    gpio_set_drive_strength(dio, GPIO_DRIVE_STRENGTH_2MA); gpio_set_drive_strength(clk, GPIO_DRIVE_STRENGTH_2MA);
    gpio_set_slew_rate(dio, GPIO_SLEW_RATE_SLOW); gpio_set_slew_rate(clk, GPIO_SLEW_RATE_SLOW);
    gpio_set_pulls(dio, true, false); gpio_disable_pulls(clk);
    gpio_put(dio, 1); gpio_put(clk, 1); gpio_set_dir(clk, GPIO_OUT); gpio_set_dir(dio, GPIO_OUT);
}
static void line_reset(void) { gpio_set_dir(dio, GPIO_OUT); bits(0xffffffff, 32); bits(0xffffffff, 32); }
static void select_swd(void) { line_reset(); bits(0xe79e, 16); line_reset(); bits(0, 8); }
static Result transfer(bool ap, bool rd, unsigned address, uint32_t value)
{
    Result r = {0, 0, 0};
    unsigned a2 = (address >> 2) & 1, a3 = (address >> 3) & 1;
    unsigned parity = (ap ? 1 : 0) ^ (rd ? 1 : 0) ^ a2 ^ a3;
    unsigned req = 1 | ((ap ? 1 : 0) << 1) | ((rd ? 1 : 0) << 2) | (a2 << 3) | (a3 << 4) | (parity << 5) | 0x80;
    gpio_set_dir(dio, GPIO_OUT); bits(req, 8); gpio_set_dir(dio, GPIO_IN);
    for (unsigned i = 0; i < turn; i++) clock_cycle();
    for (unsigned i = 0; i < 3; i++) r.ack |= read_bit() << i;
    if (r.ack == 1 && rd) {
        unsigned p = 0;
        for (unsigned i = 0; i < 32; i++) { unsigned b = read_bit(); r.data |= (uint32_t)b << i; p ^= b; }
        r.parity_ok = (p == read_bit());
        for (unsigned i = 0; i < turn; i++) clock_cycle();
        gpio_set_dir(dio, GPIO_OUT);
    } else if (r.ack == 1) {
        for (unsigned i = 0; i < turn; i++) clock_cycle();
        gpio_set_dir(dio, GPIO_OUT); bits(value, 32); bits(__builtin_parity(value), 1);
        r.parity_ok = 1; r.data = value;
    } else {
        for (unsigned i = 0; i < turn; i++) clock_cycle();
        gpio_set_dir(dio, GPIO_OUT);
    }
    bits(0, 8);
    return r;
}
static Result retry(bool ap, bool rd, unsigned a, uint32_t v)
{
    Result r = {0, 0, 0};
    for (unsigned i = 0; i < 64; i++) { r = transfer(ap, rd, a, v); if (r.ack != 2) break; busy_wait_us_32(20); }
    return r;
}
static bool good(Result r) { return r.ack == 1 && r.parity_ok; }
static bool swd_ok;
static bool dp_write(unsigned a, uint32_t v) { if (a != 0 && a != 4 && a != 8) return false; bool k = good(retry(false, false, a, v)); if (!k) swd_ok = false; return k; }
static bool ap_setup(unsigned a, uint32_t v) { if (a != 0 && a != 4) return false; bool k = good(retry(true, false, a, v)); if (!k) swd_ok = false; return k; }
static uint32_t rd32(uint32_t a)
{
    Result r = {0, 0, 0};
    if (dp_write(8, 0) && ap_setup(0, 0x23000052) && ap_setup(4, a)) {
        r = retry(true, true, 12, 0);
        if (good(r)) r = retry(false, true, 12, 0);           /* RDBUFF */
    }
    if (!good(r)) swd_ok = false;
    return r.data;
}
/* The only path to an AHB write. Everything not listed is refused and counted. */
static bool pg_mode;
static bool mcu_write(uint32_t a, uint32_t v)
{
    bool allow;
    switch (a) {
    case FMC_KEY:  allow = v == KEY1 || v == KEY2; break;
    case FMC_STAT: allow = (v & ~(STAT_PGERR | STAT_WPERR | STAT_ENDF)) == 0; break;
    case FMC_CTL:  allow = v == 0 || v == CTL_PG || v == CTL_PER || v == (CTL_PER | CTL_START) || v == CTL_LK; break;
    case FMC_ADDR: allow = (v % M_PAGE) == 0 && m_range(v, M_PAGE) && in_arm('m', v, M_PAGE); break;
    case DHCSR:    allow = v == 0xA05F0003u || v == 0xA05F0001u || v == 0xA05F0000u; break;
    case DEMCR:    allow = v == 0 || v == 1; break;
    case DBG_CTL0: allow = v == 0 || v == 0x300u; break;
    default:       allow = pg_mode && (a & 3) == 0 && m_range(a, 4) && in_arm('m', a, 4); break;
    }
    if (!allow) { violations++; swd_ok = false; return false; }
    bool k = dp_write(8, 0) && ap_setup(0, 0x23000052) && ap_setup(4, a) && good(retry(true, false, 12, v));
    Result fence = retry(false, true, 12, 0);
    k = k && good(fence);
    if (!k) swd_ok = false;
    return k;
}
static bool swd_attach(void)
{
    swd_configure(1000); select_swd();
    Result id = retry(false, true, 0, 0);
    if (!good(id) || id.data != M_DPIDR) return false;
    swd_ok = true;
    if (!(dp_write(0, 0x1e) && dp_write(8, 0) && dp_write(4, 0x50000000))) return false;
    for (unsigned i = 0; i < 100; i++) {
        Result c = retry(false, true, 4, 0);
        if (good(c) && (c.data & 0xa0000000u) == 0xa0000000u) return true;
        busy_wait_us_32(100);
    }
    return false;
}
static bool m_halted(void) { return (rd32(DHCSR) & S_HALT) != 0 && swd_ok; }

static void m_begin(void)
{
    session = S_NONE; arm.on = false; pg_mode = false;
    spi_release();
    nrst(true); sleep_ms(5);
    if (!nrst_is_low()) { nrst(false); err("nrst_not_low"); return; }
    if (!swd_attach()) { swd_release(); err("swd_attach_failed"); return; }   /* reset stays held */
    /* catch the core at its reset vector, then release NRST (a pin reset, not SWRSTF) */
    bool ok = mcu_write(DEMCR, 1) && mcu_write(DHCSR, 0xA05F0003u);
    nrst(false);
    bool halted = false;
    for (unsigned i = 0; ok && i < 100; i++) { if (m_halted()) { halted = true; break; } sleep_ms(1); }
    ok = ok && halted && mcu_write(DBG_CTL0, 0x300u);   /* hold FWDGT/WWDGT while halted */
    uint32_t pid = rd32(FMC_PID), obstat = rd32(FMC_OBSTAT), stat = rd32(FMC_STAT), ctl = rd32(FMC_CTL);
    uint32_t uid0 = rd32(UID_BASE), uid1 = rd32(UID_BASE + 4), uid2 = rd32(UID_BASE + 8);
    ok = ok && swd_ok && pid == M_FMC_PID && (obstat & 0x7u) == 0 && !(stat & STAT_BUSY);
    printf("{\"kind\":\"m_session\",\"halted\":%s,\"fmc_pid\":\"%08lx\",\"obstat\":\"%08lx\",\"stat\":\"%08lx\",\"ctl\":\"%08lx\",\"uid\":[\"%08lx\",\"%08lx\",\"%08lx\"],\"ok\":%s,\"writable\":\"0x%08x-0x%08x\"%s}\n",
           halted ? "true" : "false", (unsigned long)pid, (unsigned long)obstat, (unsigned long)stat, (unsigned long)ctl,
           (unsigned long)uid0, (unsigned long)uid1, (unsigned long)uid2, ok ? "true" : "false", M_LO, M_HI - 1,
           ok ? "" : ",\"error\":\"mcu_not_ready_reset_held\"");
    if (!ok) {                                         /* hold reset; undo the vector catch so a later release boots normally */
        nrst(true); sleep_ms(2); swd_ok = true;
        mcu_write(DEMCR, 0); mcu_write(DHCSR, 0xA05F0000u); mcu_write(DBG_CTL0, 0);
        swd_release(); return;
    }
    session = S_M;
}

/* Exactly one final line per command: m_ready prints the error itself when it fails. */
static bool m_ready(void)
{
    if (session != S_M) { err("no_m_session"); return false; }
    swd_ok = true;
    if (!m_halted()) { session = S_NONE; arm.on = false; nrst(true); err("mcu_no_longer_halted_reset_asserted"); return false; }
    return true;
}
static bool fmc_wait(uint32_t timeout_us, uint32_t *stat)
{
    uint64_t t0 = time_us_64();
    do { *stat = rd32(FMC_STAT); if (!swd_ok) return false; if (!(*stat & STAT_BUSY)) return true; } while (time_us_64() - t0 < timeout_us);
    return false;
}
static bool fmc_unlock(void)
{
    if (rd32(FMC_CTL) & CTL_LK) { mcu_write(FMC_KEY, KEY1); mcu_write(FMC_KEY, KEY2); }
    return swd_ok && !(rd32(FMC_CTL) & CTL_LK);
}
static void fmc_lock(void) { pg_mode = false; mcu_write(FMC_CTL, 0); mcu_write(FMC_CTL, CTL_LK); }

static bool m_blank(uint32_t a, uint32_t n)
{
    for (uint32_t i = 0; i < n; i += 4) if (rd32(a + i) != 0xFFFFFFFFu || !swd_ok) return false;
    return true;
}

static void m_erase(uint32_t a)
{
    if (!m_ready()) return;
    if ((a % M_PAGE) || !m_range(a, M_PAGE) || !in_arm('m', a, M_PAGE)) { violations++; err("m_erase_outside_armed_window"); return; }
    uint32_t st = 0;
    bool ok = fmc_unlock() && fmc_wait(10000u, &st) && mcu_write(FMC_STAT, STAT_PGERR | STAT_WPERR | STAT_ENDF) &&
              mcu_write(FMC_CTL, CTL_PER) && mcu_write(FMC_ADDR, a) && mcu_write(FMC_CTL, CTL_PER | CTL_START);
    bool done = ok && fmc_wait(1000000u, &st);         /* page erase, VERIFY max time */
    bool errs = (st & (STAT_PGERR | STAT_WPERR)) != 0;
    mcu_write(FMC_CTL, 0);
    bool blank = done && !errs && m_blank(a, M_PAGE);
    printf("{\"kind\":\"m_erased\",\"addr\":\"%08lx\",\"done\":%s,\"stat\":\"%08lx\",\"blank\":%s}\n", (unsigned long)a, done ? "true" : "false", (unsigned long)st, blank ? "true" : "false");
}

static void m_program(uint32_t a, const uint8_t *d, uint32_t n)
{
    if (!m_ready()) return;
    if (!n || (n & 3) || (a & 3) || n > 256 || !m_range(a, n) || !in_arm('m', a, n)) { violations++; err("m_program_outside_armed_window"); return; }
    for (uint32_t i = 0; i < n; i += 4) {               /* the FMC programs only erased words (else PGERR) */
        uint32_t w; memcpy(&w, d + i, 4);
        if (w != 0xFFFFFFFFu && rd32(a + i) != 0xFFFFFFFFu) { err("m_target_not_erased"); return; }
    }
    uint32_t st = 0; bool ok = fmc_unlock() && fmc_wait(10000u, &st) && mcu_write(FMC_STAT, STAT_PGERR | STAT_WPERR | STAT_ENDF);
    if (ok) { ok = mcu_write(FMC_CTL, CTL_PG); pg_mode = ok; }
    for (uint32_t i = 0; ok && i < n; i += 4) {
        uint32_t w; memcpy(&w, d + i, 4);              /* little-endian, as the image file */
        if (w == 0xFFFFFFFFu) continue;
        ok = mcu_write(a + i, w) && fmc_wait(5000u, &st) && !(st & (STAT_PGERR | STAT_WPERR));
    }
    pg_mode = false; mcu_write(FMC_CTL, 0);
    bool same = ok;
    for (uint32_t i = 0; same && i < n; i += 4) { uint32_t w; memcpy(&w, d + i, 4); same = rd32(a + i) == w && swd_ok; }
    printf("{\"kind\":\"m_programmed\",\"addr\":\"%08lx\",\"n\":%lu,\"stat\":\"%08lx\",\"verified\":%s}\n", (unsigned long)a, (unsigned long)n, (unsigned long)st, same ? "true" : "false");
}

/* Leave the MCU running its normal boot: clear the debug catch while reset is held,
 * then release NRST (pin reset; RCU sees PINRSTF, not SWRSTF). */
static void m_end(bool keep_reset)
{
    if (session == S_M) fmc_lock();
    session = S_NONE; arm.on = false;
    nrst(true); sleep_ms(2);
    bool ok = swd_attach() && mcu_write(DEMCR, 0) && mcu_write(DHCSR, 0xA05F0000u) && mcu_write(DBG_CTL0, 0);
    swd_release();
    if (!keep_reset) nrst(false);
    printf("{\"kind\":\"m_ended\",\"debug_cleared\":%s,\"nrst_held\":%s}\n", ok ? "true" : "false", keep_reset ? "true" : "false");
}

/* ================================================================== read / CRC / arm / final */
static bool read_any(uint32_t a, uint8_t *d, uint32_t n)
{
    if (session == S_X) { if (a >= X_SIZE || n > X_SIZE - a) return false; x_read(a, d, n); return true; }
    if (session == S_M) {
        if ((a & 3) || (n & 3)) return false;
        swd_ok = true;
        for (uint32_t i = 0; i < n; i += 4) { uint32_t w = rd32(a + i); memcpy(d + i, &w, 4); }
        return swd_ok;
    }
    return false;
}
static bool crc_range(uint32_t a, uint32_t n, uint32_t *crc)
{
    uint32_t c = 0;
    while (n) {
        uint32_t k = n > X_PAGE ? X_PAGE : n;
        if (!read_any(a, buf, k)) return false;
        c = crc32_update(c, buf, k); a += k; n -= k;
    }
    *crc = c;
    return true;
}

static void do_arm(char t, uint32_t lo, uint32_t len, uint32_t crc)
{
    uint32_t unit = t == 'x' ? X_SECTOR : M_PAGE;
    bool ok = (t == 'x' && session == S_X && x_range(lo, len)) || (t == 'm' && session == S_M && m_range(lo, len));
    ok = ok && len && !(lo % unit) && !(len % unit);
    if (!ok) { arm.on = false; violations++; err("arm_refused"); return; }
    arm.on = true; arm.tgt = t; arm.lo = lo; arm.hi = lo + len; arm.crc = crc; arm.t0 = time_us_64();
    printf("{\"kind\":\"armed\",\"target\":\"%c\",\"lo\":\"%08lx\",\"hi\":\"%08lx\",\"crc\":\"%08lx\",\"expires_s\":600}\n",
           t, (unsigned long)arm.lo, (unsigned long)arm.hi, (unsigned long)crc);
}
static void do_final(void)
{
    if (!arm_alive()) { err("not_armed"); return; }
    uint32_t c = 0;
    swd_ok = true;
    bool rd = (arm.tgt == 'x' ? x_checks_ok() : (session == S_M && m_halted())) && crc_range(arm.lo, arm.hi - arm.lo, &c);
    if (arm.tgt == 'm' && session == S_M) fmc_lock();
    bool match = rd && c == arm.crc;
    printf("{\"kind\":\"final\",\"target\":\"%c\",\"lo\":\"%08lx\",\"hi\":\"%08lx\",\"crc\":\"%08lx\",\"expected\":\"%08lx\",\"match\":%s}\n",
           arm.tgt, (unsigned long)arm.lo, (unsigned long)arm.hi, (unsigned long)c, (unsigned long)arm.crc, match ? "true" : "false");
    arm.on = false;
}

static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static int parse_hex_bytes(const char *s, uint8_t *out, int max)
{
    int n = 0;
    while (*s == ' ') s++;
    while (s[0] && s[1] && n < max) {
        int h = hexval(s[0]), l = hexval(s[1]);
        if (h < 0 || l < 0) return -1;
        out[n++] = (uint8_t)(h << 4 | l); s += 2;
    }
    return (*s == 0 || *s == '\r') ? n : -1;
}

/* ---- MON-04 service heartbeat to the GD32 console (fw/pico.h), OFF unless 'P1'.
 * GP2 is wired to PA10 (GD32 USART0 RX). GP2 has no UART TX function, so 8N1 at 115200 is
 * bit-banged with interrupts off for one byte (~87 us) at a time. The line is only driven while
 * the heartbeat is on, no Flash session is open and NRST is released; otherwise GP2 is an
 * input, so nothing reaches the factory firmware unless the operator asks for it.
 * Line: "@pico <ver> <clk_hz> <usb 0/1> <activity> <ram_free> *<XX>\r", XX = 8-bit sum of the
 * characters before " *". activity = commands handled; ram_free = RAM between .bss and the
 * stack limit not taken by the malloc arena. */
#define P_HB     2
#define HB_BAUD  115200u
#define HB_MS    2000u
extern char __StackLimit, __bss_end__;
static bool hb_on;
static uint32_t hb_cmds;
static void hb_pin(bool drive)
{
    if (drive) { gpio_put(P_HB, 1); gpio_set_dir(P_HB, GPIO_OUT); }
    else { gpio_set_dir(P_HB, GPIO_IN); gpio_disable_pulls(P_HB); }
}
static void hb_byte(uint8_t v)
{
    uint32_t bit = clock_get_hz(clk_sys) / HB_BAUD, irq = save_and_disable_interrupts();
    uint32_t frame = 0x200u | ((uint32_t)v << 1);             /* start 0, 8 data LSB first, stop 1 */
    for (unsigned i = 0; i < 10; i++) { gpio_put(P_HB, (frame >> i) & 1u); busy_wait_at_least_cycles(bit); }
    restore_interrupts(irq);
}
static void hb_send(void)
{
    char s[80]; unsigned sum = 0, i; int n;
    uint32_t ram_free = (uint32_t)(&__StackLimit - &__bss_end__) - (uint32_t)mallinfo().arena;
    n = snprintf(s, sizeof s, "@pico " VERSION " %lu %d %lu %lu", (unsigned long)clock_get_hz(clk_sys),
                 stdio_usb_connected() ? 1 : 0, (unsigned long)hb_cmds, (unsigned long)ram_free);
    if (n <= 0 || n > 60) return;
    for (i = 0; i < (unsigned)n; i++) sum += (uint8_t)s[i];
    snprintf(s + n, sizeof s - (size_t)n, " *%02X\r", sum & 0xFFu);
    for (i = 0; s[i]; i++) hb_byte((uint8_t)s[i]);
}

int main(void)
{
    absolute_time_t hb_next = get_absolute_time();
    gpio_init_mask(SPI_PINS | (1u << P_NRST) | (1u << P_DIO) | (1u << P_CLK) | (1u << P_HB));
    hb_pin(false);
    spi_release(); swd_release();
    gpio_set_dir(P_NRST, GPIO_IN); gpio_disable_pulls(P_NRST);
    stdio_init_all(); stdio_set_translate_crlf(&stdio_usb, false);
    static char line[600]; unsigned n = 0;
    static uint8_t data[256];
    for (;;) {
        int c = getchar_timeout_us(1000);
        {
            bool may = hb_on && session == S_NONE && !nrst_is_low();
            hb_pin(may);
            if (may && absolute_time_diff_us(hb_next, get_absolute_time()) >= 0) { hb_send(); hb_next = make_timeout_time_ms(HB_MS); }
        }
        if (c < 0) continue;
        if (c != '\r' && c != '\n') { if (n < sizeof line - 1) line[n++] = (char)c; else n = sizeof line; continue; }
        if (n >= sizeof line) { n = 0; err("line_too_long"); continue; }
        line[n] = 0; n = 0;
        hb_cmds++;
        unsigned long a, b, k; char t;
        switch (line[0]) {
        case '?':
            printf("{\"kind\":\"flash_writer\",\"version\":\"" VERSION "\",\"storage\":\"RAM\",\"session\":\"%s\",\"armed\":%s,\"nrst_low\":%s,\"violations\":%u,"
                   "\"x_writable\":\"0x%06x-0x%06x\",\"m_writable\":\"0x%08x-0x%08x\"}\n",
                   session == S_X ? "x" : session == S_M ? "m" : "none", arm_alive() ? "true" : "false", nrst_is_low() ? "true" : "false",
                   violations, X_LO, X_HI - 1, M_LO, M_HI - 1);
            break;
        case 'X': if (session != S_NONE) err("end_session_first"); else x_begin(); break;
        case 'M': if (session != S_NONE) err("end_session_first"); else m_begin(); break;
        case 'A':
            if (sscanf(line + 1, " %c %lx %lx %lx", &t, &a, &b, &k) == 4) do_arm(t, (uint32_t)a, (uint32_t)b, (uint32_t)k);
            else err("arm_arguments");
            break;
        case 'E':
            if (sscanf(line + 1, " %lx", &a) != 1) { err("erase_arguments"); break; }
            if (session == S_X) x_erase((uint32_t)a); else if (session == S_M) m_erase((uint32_t)a); else err("no_session");
            break;
        case 'W': {
            char *sp;
            a = strtoul(line + 1, &sp, 16);
            int nb = parse_hex_bytes(sp, data, sizeof data);
            if (sp == line + 1 || nb <= 0) { err("write_arguments"); break; }
            if (session == S_X) x_program((uint32_t)a, data, (uint32_t)nb); else if (session == S_M) m_program((uint32_t)a, data, (uint32_t)nb); else err("no_session");
            break; }
        case 'R':
            if (sscanf(line + 1, " %lx %lx", &a, &b) != 2 || !b || b > 256) { err("read_arguments"); break; }
            if (!read_any((uint32_t)a, data, (uint32_t)b)) { err("read_failed"); break; }
            printf("{\"kind\":\"read\",\"addr\":\"%08lx\",\"hex\":\"", a);
            for (unsigned i = 0; i < b; i++) printf("%02x", data[i]);
            puts("\"}");
            break;
        case 'C': {
            uint32_t crc;
            if (sscanf(line + 1, " %lx %lx", &a, &b) != 2 || !b) { err("crc_arguments"); break; }
            if (!crc_range((uint32_t)a, (uint32_t)b, &crc)) { err("crc_read_failed"); break; }
            printf("{\"kind\":\"crc\",\"addr\":\"%08lx\",\"len\":\"%08lx\",\"crc\":\"%08lx\"}\n", a, b, (unsigned long)crc);
            break; }
        case 'F': do_final(); break;
        case 'Z': {                                       /* end session; 'Z1' keeps NRST held */
            bool keep = line[1] == '1';
            if (session == S_M) m_end(keep);
            else { session = S_NONE; arm.on = false; spi_release(); swd_release(); if (!keep) nrst(false); printf("{\"kind\":\"ended\",\"nrst_held\":%s}\n", keep ? "true" : "false"); }
            break; }
        case 'H':                                         /* hold NRST with no session (power-cycle the board with the GD32 held, so the FPGA stays unconfigured) */
            if (session != S_NONE) { err("end_session_first"); break; }
            nrst(true); sleep_ms(2); printf("{\"kind\":\"nrst_held\",\"nrst_low\":%s}\n", nrst_is_low() ? "true" : "false");
            break;
        case 'P':                                         /* MON-04 heartbeat: P1 on, P0 off (default off) */
            if (line[1] != '0' && line[1] != '1') { err("heartbeat_arguments"); break; }
            hb_on = line[1] == '1'; hb_next = get_absolute_time();
            printf("{\"kind\":\"heartbeat\",\"on\":%s,\"pin\":\"GP2\",\"period_ms\":%u}\n", hb_on ? "true" : "false", HB_MS);
            break;
        default: err("unknown_command");
        }
    }
}
