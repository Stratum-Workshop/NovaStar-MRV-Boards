// MRV308_Rebuild - Pico service bridge (RAM or Pico Flash) for volatile FPGA tests.
// rebuild-6.2 adds the active-high GP14 power relay; JTAG timing is unchanged from 6.1.
// FPGA JTAG is shared with pico_jtag/jtag_extra.inc: GP18 TDO, GP19 TCK, GP20 TMS, GP21 TDI.
// The bridge-6.1 Pause end state is preserved. One image covers 'h' halt, 'J' SRAM load,
// bring-up and 'z' release. The common GP14 relay helper releases board signals before OFF.
// 2026-12-14: relay, halt/release, BYPASS/Pause-DR and full factory readback qualified.
// Full burst/EBR loading and the new network stack still need hardware acceptance.
//
// Purpose (README step 8): while the Rebuild FPGA image is loaded into SRAM over JTAG (was
// USB-Blaster; audit 07 finding 4), the GD32 is halted, so this bridge does the GD32's boot
// job over the new SPI register link (rtl/spi_regs_slave.v): write MAC/NET_CTRL/ports, read
// status and counters, drive the PHY over MDIO.
//
// The new SPI slave needs chip select on PA4 (FPGA P8), and there is no Pico wire to
// PA4. With the core halted, PA4 is made a GD32 output through SWD and toggled with
// GPIOA_BOP writes around every transaction. SCK/MOSI/MISO are the Pico's GP1/GP3/GP7
// (PA5/PA7/PA6, inputs on the halted GD32); GP5 holds the external Flash /CS (PA15) high
// for the whole session, so the GD25Q32 never sees a command.
//
// Nothing persistent is written. The SWD write allow-list contains GPIOA/GPIOB mode, output
// type and bit-operate registers (only the PA4, PB4 and PB7 fields, against values saved
// at halt), RCU_AHBEN (GPIO clocks), DBG_CTL0, DEMCR and DHCSR - no Flash, option byte,
// FMC or AIRCR address. 'z' clears the debug catch and releases NRST: a pin reset after
// which the factory firmware boots and reconfigures the FPGA from Flash.
//
// SWD, halt and MDIO sequences are taken from the verified bridge-5.0
// (Investigation_2026-12-02/telemetry_2026-12-03/pico_telemetry/bridge.c).
// Protocol: one command per line; zero or more info lines, exactly one final line.
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "pico/stdio_usb.h"
#include "hardware/gpio.h"
#include "hardware/clocks.h"

#define VERSION "rebuild-6.2"
#ifdef MRV_BRIDGE_FLASH
#define STORAGE "Flash"
#else
#define STORAGE "RAM"
#endif
#define P_SCK 1
#define P_MOSI 3
#define P_FCS 5            /* external Flash /CS (PA15): held high */
#define P_NRST 6
#define P_MISO 7
#define P_DIO 10
#define P_CLK 11

#define RCU_AHBEN   0x40021014u
#define GPIOA_CTL   0x48000000u
#define GPIOA_ISTAT 0x48000010u
#define GPIOA_BOP   0x48000018u
#define GPIOB_CTL   0x48000400u
#define GPIOB_OMODE 0x48000404u
#define GPIOB_ISTAT 0x48000410u
#define GPIOB_BOP   0x48000418u
#define DHCSR       0xE000EDF0u
#define DEMCR       0xE000EDFCu
#define DBG_CTL0    0xE0042004u
#define S_HALT      0x00020000u
#define DPIDR_GD32  0x2BA01477u

static bool session;                     /* halted and prepared */
static bool mdio_ready;                  /* PB4/PB7 configured (only after the FPGA load) */
static uint32_t ahb0, a_ctl0, b_ctl0, b_om0;
static unsigned refused;

/* ================================================================== SWD (bridge-5.0) */
static unsigned dio = P_DIO, clk = P_CLK;
static uint32_t delay_cycles = 62;
typedef struct { uint32_t data; unsigned ack, parity_ok; } Result;
static inline void delay_half(void) { busy_wait_at_least_cycles(delay_cycles); }
static inline void clock_cycle(void) { gpio_put(clk, 0); delay_half(); gpio_put(clk, 1); delay_half(); }
static inline void write_bit(unsigned b) { gpio_put(dio, b & 1); clock_cycle(); }
static inline unsigned read_bit(void) { gpio_put(clk, 0); delay_half(); unsigned v = gpio_get(dio); gpio_put(clk, 1); delay_half(); return v; }
static void bits(uint32_t v, unsigned n) { for (unsigned i = 0; i < n; i++) write_bit(v >> i); }
static void swd_release(void) { gpio_set_dir(P_DIO, GPIO_IN); gpio_set_dir(P_CLK, GPIO_IN); gpio_disable_pulls(P_DIO); gpio_disable_pulls(P_CLK); }
static void swd_configure(void)
{
    swd_release();
    delay_cycles = clock_get_hz(clk_sys) / (2u * 1000u * 1000u); if (!delay_cycles) delay_cycles = 1;   /* 1 MHz */
    gpio_set_drive_strength(dio, GPIO_DRIVE_STRENGTH_2MA); gpio_set_drive_strength(clk, GPIO_DRIVE_STRENGTH_2MA);
    gpio_set_slew_rate(dio, GPIO_SLEW_RATE_SLOW); gpio_set_slew_rate(clk, GPIO_SLEW_RATE_SLOW);
    gpio_set_pulls(dio, true, false); gpio_disable_pulls(clk);
    gpio_put(dio, 1); gpio_put(clk, 1); gpio_set_dir(clk, GPIO_OUT); gpio_set_dir(dio, GPIO_OUT);
}
static void line_reset(void) { gpio_set_dir(dio, GPIO_OUT); bits(0xffffffff, 32); bits(0xffffffff, 32); }
static Result transfer(bool ap, bool rd, unsigned address, uint32_t value)
{
    Result r = {0, 0, 0};
    unsigned a2 = (address >> 2) & 1, a3 = (address >> 3) & 1;
    unsigned parity = (ap ? 1 : 0) ^ (rd ? 1 : 0) ^ a2 ^ a3;
    unsigned req = 1 | ((ap ? 1 : 0) << 1) | ((rd ? 1 : 0) << 2) | (a2 << 3) | (a3 << 4) | (parity << 5) | 0x80;
    gpio_set_dir(dio, GPIO_OUT); bits(req, 8); gpio_set_dir(dio, GPIO_IN); clock_cycle();
    for (unsigned i = 0; i < 3; i++) r.ack |= read_bit() << i;
    if (r.ack == 1 && rd) {
        unsigned p = 0;
        for (unsigned i = 0; i < 32; i++) { unsigned b = read_bit(); r.data |= (uint32_t)b << i; p ^= b; }
        r.parity_ok = (p == read_bit());
        clock_cycle(); gpio_set_dir(dio, GPIO_OUT);
    } else if (r.ack == 1) {
        clock_cycle(); gpio_set_dir(dio, GPIO_OUT); bits(value, 32); bits(__builtin_parity(value), 1);
        r.parity_ok = 1; r.data = value;
    } else { clock_cycle(); gpio_set_dir(dio, GPIO_OUT); }
    bits(0, 8);
    return r;
}
static Result retry(bool ap, bool rd, unsigned a, uint32_t v)
{
    Result r = {0, 0, 0};
    for (unsigned i = 0; i < 32; i++) { r = transfer(ap, rd, a, v); if (r.ack != 2) break; busy_wait_us_32(10); }
    return r;
}
static bool good(Result r) { return r.ack == 1 && r.parity_ok; }
static bool net_ok;
static bool dp_write(unsigned a, uint32_t v) { bool k = (a == 0 || a == 4 || a == 8) && good(retry(false, false, a, v)); if (!k) net_ok = false; return k; }
static bool ap_setup(unsigned a, uint32_t v) { bool k = (a == 0 || a == 4) && good(retry(true, false, a, v)); if (!k) net_ok = false; return k; }
static uint32_t rd32(uint32_t a)
{
    Result r = {0, 0, 0};
    if (dp_write(8, 0) && ap_setup(0, 0x23000052) && ap_setup(4, a)) { r = retry(true, true, 12, 0); if (good(r)) r = retry(false, true, 12, 0); }
    if (!good(r)) net_ok = false;
    return r.data;
}
static bool wr_allowed(uint32_t a, uint32_t v)
{
    switch (a) {
    case GPIOA_BOP:   return v == (1u << 4) || v == (1u << 20);                 /* PA4 set / reset only */
    case GPIOB_BOP:   return (v & ~0x00900090u) == 0;                          /* PB4, PB7 only */
    case GPIOA_CTL:   return v == ((a_ctl0 & ~(3u << 8)) | (1u << 8));         /* PA4 -> output */
    case GPIOB_CTL:   return v == ((b_ctl0 & ~((3u << 8) | (3u << 14))) | (1u << 8) | (1u << 14));
    case GPIOB_OMODE: return v == ((b_om0 & ~(1u << 4)) | (1u << 7));          /* PB4 push-pull, PB7 open drain */
    case RCU_AHBEN:   return v == (ahb0 | 0x60000u);                           /* GPIOA/GPIOB clocks */
    case DBG_CTL0:    return v == 0 || v == 0x300u;
    case DEMCR:       return v == 0 || v == 1;
    case DHCSR:       return v == 0xA05F0003u || v == 0xA05F0000u;
    default:          return false;
    }
}
static bool wr32(uint32_t a, uint32_t v)
{
    if (!wr_allowed(a, v)) { refused++; net_ok = false; return false; }
    bool k = dp_write(8, 0) && ap_setup(0, 0x23000052) && ap_setup(4, a) && good(retry(true, false, 12, v));
    Result f = retry(false, true, 12, 0);
    k = k && good(f);
    if (!k) net_ok = false;
    return k;
}
static void nrst(bool low) { gpio_put(P_NRST, 0); gpio_set_dir(P_NRST, low ? GPIO_OUT : GPIO_IN); }
static bool attach(void)
{
    swd_configure(); line_reset(); bits(0xe79e, 16); line_reset(); bits(0, 8);
    Result id = retry(false, true, 0, 0);
    if (!good(id) || id.data != DPIDR_GD32) return false;
    net_ok = true;
    if (!(dp_write(0, 0x1e) && dp_write(8, 0) && dp_write(4, 0x50000000))) return false;
    for (unsigned i = 0; i < 100; i++) { Result c = retry(false, true, 4, 0); if (good(c) && (c.data & 0xa0000000u) == 0xa0000000u) return true; busy_wait_us_32(100); }
    return false;
}
static void err(const char *e) { printf("{\"error\":\"%s\"}\n", e); }

/* every command re-attaches and confirms the core is still halted (bridge-5.0 rule) */
static bool still_halted(void)
{
    if (!session) { err("not_halted_run_h_first"); return false; }
    if (!attach()) { err("swd_attach"); swd_release(); return false; }
    if (!(rd32(DHCSR) & S_HALT) || !net_ok) {
        session = false; nrst(true); swd_release();
        err("mcu_no_longer_halted_reset_asserted");
        return false;
    }
    return true;
}

/* ================================================================== FPGA SPI, CS via SWD */
static void pa4(bool high) { wr32(GPIOA_BOP, high ? (1u << 4) : (1u << 20)); }
static uint8_t spi_byte(uint8_t v)
{
    /* mode 3: SCK idles high. The slave updates MISO right after each rising edge, so MISO
     * is sampled before the rising edge, half a period after the previous update. */
    uint8_t in = 0;
    for (int b = 7; b >= 0; b--) {
        gpio_put(P_SCK, 0); gpio_put(P_MOSI, (v >> b) & 1); busy_wait_us_32(1);
        in = (uint8_t)((in << 1) | gpio_get(P_MISO));
        gpio_put(P_SCK, 1); busy_wait_us_32(1);
    }
    return in;
}
static bool cs_begin(void) { gpio_put(P_SCK, 1); pa4(false); busy_wait_us_32(2); return net_ok; }
static void cs_end(void) { busy_wait_us_32(2); pa4(true); busy_wait_us_32(2); }

static void fpga_read(uint32_t addr, unsigned n)
{
    static uint8_t b[256];
    if (!still_halted()) return;
    if (!cs_begin()) { cs_end(); err("pa4_low_failed"); swd_release(); return; }
    spi_byte(0x53); spi_byte((uint8_t)(addr >> 8)); spi_byte((uint8_t)addr); spi_byte(0x00);
    for (unsigned i = 0; i < n; i++) b[i] = spi_byte(0x00);
    cs_end();
    bool ok = net_ok;
    swd_release();
    printf("{\"kind\":\"fpga_read\",\"addr\":\"%04lx\",\"ok\":%s,\"hex\":\"", (unsigned long)addr, ok ? "true" : "false");
    for (unsigned i = 0; i < n; i++) printf("%02x", b[i]);
    puts("\"}");
}
static void fpga_write(uint32_t addr, const uint8_t *d, unsigned n)
{
    if (!still_halted()) return;
    if (!cs_begin()) { cs_end(); err("pa4_low_failed"); swd_release(); return; }
    spi_byte(0x45); spi_byte((uint8_t)(addr >> 8)); spi_byte((uint8_t)addr);
    for (unsigned i = 0; i < n; i++) spi_byte(d[i]);
    cs_end();
    bool ok = net_ok;
    swd_release();
    printf("{\"kind\":\"fpga_write\",\"addr\":\"%04lx\",\"n\":%u,\"ok\":%s}\n", (unsigned long)addr, n, ok ? "true" : "false");
}
static void fpga_short(uint8_t op)               /* 5A snapshot, 3C events */
{
    if (!still_halted()) return;
    if (!cs_begin()) { cs_end(); err("pa4_low_failed"); swd_release(); return; }
    spi_byte(op); uint8_t e = op == 0x3C ? spi_byte(0) : 0;
    cs_end();
    bool ok = net_ok;
    swd_release();
    if (op == 0x3C) printf("{\"kind\":\"fpga_events\",\"events\":\"%02x\",\"ok\":%s}\n", e, ok ? "true" : "false");
    else printf("{\"kind\":\"fpga_snapshot\",\"ok\":%s}\n", ok ? "true" : "false");
}

/* ================================================================== MDIO through SWD (bridge-5.0) */
static void mdio_levels(unsigned c, unsigned d)
{
    uint32_t set = (c ? 16u : 0) | (d ? 128u : 0), clear = (c ? 0 : 16u) | (d ? 0 : 128u);
    if (net_ok) wr32(GPIOB_BOP, set | (clear << 16));
}
static void mdio_out(unsigned bit) { mdio_levels(0, bit); mdio_levels(1, bit); mdio_levels(0, bit); }
static unsigned mdio_in(void) { mdio_levels(0, 1); mdio_levels(1, 1); unsigned v = (rd32(GPIOB_ISTAT) >> 7) & 1; mdio_levels(0, 1); return v; }
static void mdio_bits(uint32_t v, unsigned n) { for (unsigned i = n; i > 0; i--) mdio_out((v >> (i - 1)) & 1); }
static uint16_t mdio_read_reg(unsigned phy, unsigned reg, unsigned *ta)
{
    mdio_bits(0xffffffff, 32); mdio_bits(1, 2); mdio_bits(2, 2); mdio_bits(phy, 5); mdio_bits(reg, 5);
    mdio_levels(0, 1); unsigned ack = mdio_in(); uint16_t v = 0;
    for (unsigned i = 0; i < 16; i++) v = (uint16_t)((v << 1) | mdio_in());
    mdio_in(); mdio_in(); *ta = ack; return v;
}
static void mdio_write_reg(unsigned phy, unsigned reg, uint16_t v)
{
    mdio_bits(0xffffffff, 32); mdio_bits(1, 2); mdio_bits(1, 2); mdio_bits(phy, 5); mdio_bits(reg, 5);
    mdio_bits(2, 2); mdio_bits(v, 16); mdio_in(); mdio_in();
}
static bool mdio_setup(void)                      /* PB4 MDC push-pull, PB7 MDIO open drain released (bridge-5.0 'h') */
{
    if (mdio_ready) return true;
    mdio_levels(0, 1);
    mdio_ready = wr32(GPIOB_OMODE, (b_om0 & ~(1u << 4)) | (1u << 7)) &&
                 wr32(GPIOB_CTL, (b_ctl0 & ~((3u << 8) | (3u << 14))) | (1u << 8) | (1u << 14));
    return mdio_ready;
}
static void phy_access(unsigned phy, unsigned page, unsigned reg, bool write, unsigned value)
{
    if ((phy != 2 && phy != 3) || page > 0xFFFF || reg > 30) { err("phy_arguments"); return; }
    /* same write allow-list as bridge-5.0: BMCR, RGMII delays, CLKOUT control */
    if (write && !((page == 0 && reg == 0) || (page == 0xd08 && (reg == 0x11 || reg == 0x15)) || (page == 0xa43 && reg == 0x19))) { refused++; err("phy_write_allowlist"); return; }
    if (!still_halted()) return;
    if (!mdio_setup()) { swd_release(); err("mdio_pin_setup_failed"); return; }
    unsigned ta; uint16_t oldpage = mdio_read_reg(phy, 31, &ta); bool ok = !ta && net_ok;
    mdio_write_reg(phy, 31, (uint16_t)page); uint16_t before = mdio_read_reg(phy, reg, &ta); ok = ok && !ta && net_ok;
    if (write && ok) mdio_write_reg(phy, reg, (uint16_t)value);
    uint16_t after = mdio_read_reg(phy, reg, &ta); ok = ok && !ta && net_ok;
    mdio_write_reg(phy, 31, oldpage);
    ok = ok && net_ok;
    swd_release();
    printf("{\"kind\":\"phy_access\",\"phy\":%u,\"page\":\"%04x\",\"reg\":%u,\"write\":%s,\"before\":\"%04x\",\"after\":\"%04x\",\"success\":%s}\n",
           phy, page, reg, write ? "true" : "false", before, after, ok ? "true" : "false");
}

/* ================================================================== halt / release */
static void spi_pins_drive(void)
{
    gpio_put(P_FCS, 1); gpio_set_dir(P_FCS, GPIO_OUT);           /* Flash deselected first */
    gpio_put(P_SCK, 1); gpio_set_dir(P_SCK, GPIO_OUT);           /* mode 3 idle */
    gpio_put(P_MOSI, 0); gpio_set_dir(P_MOSI, GPIO_OUT);
    gpio_set_dir(P_MISO, GPIO_IN); gpio_disable_pulls(P_MISO);
}
static void spi_pins_release(void)
{
    gpio_set_dir(P_SCK, GPIO_IN); gpio_set_dir(P_MOSI, GPIO_IN); gpio_set_dir(P_MISO, GPIO_IN); gpio_set_dir(P_FCS, GPIO_IN);
}

static void halt_prepare(void)
{
    if (session) { err("already_halted"); return; }
    spi_pins_release();
    nrst(true); sleep_ms(2);
    bool ok = attach();
    if (ok) ok = wr32(DEMCR, 1) && wr32(DHCSR, 0xA05F0003u);
    bool halted = false;
    if (ok) {                                         /* caught at the reset vector: no factory code runs */
        nrst(false);
        for (unsigned i = 0; i < 100; i++) { if (rd32(DHCSR) & S_HALT) { halted = true; break; } sleep_ms(1); }
        ok = halted && net_ok;
    }
    uint32_t am = rd32(GPIOA_CTL);
    /* reset state: PA4/PA5/PA6/PA7/PA15 inputs, so the Pico may drive SCK/MOSI/Flash CS */
    ok = ok && (am & ((3u << 8) | (3u << 10) | (3u << 12) | (3u << 14) | (3u << 30))) == 0;
    if (ok) {
        ahb0 = rd32(RCU_AHBEN); ok = wr32(RCU_AHBEN, ahb0 | 0x60000u) && wr32(DBG_CTL0, 0x300u);
        a_ctl0 = rd32(GPIOA_CTL); b_ctl0 = rd32(GPIOB_CTL); b_om0 = rd32(GPIOB_OMODE);
        /* PB4 (MDC) is also the FPGA DCLK, so it stays an input here: the USB-Blaster SRAM
         * load follows this command, and earlier loads were done with PB4 undriven. The MDIO
         * pins are configured by the first PHY access (mdio_setup), after the load. */
        mdio_ready = false;
        /* PA4: latch high first, then output - FPGA chip select stays inactive */
        ok = ok && wr32(GPIOA_BOP, 1u << 4) && wr32(GPIOA_CTL, (a_ctl0 & ~(3u << 8)) | (1u << 8));
    }
    bool pa4_hi = false, pa4_lo = false;
    if (ok) {
        spi_pins_drive();
        pa4_hi = (rd32(GPIOA_ISTAT) >> 4) & 1;          /* pin level read back */
        pa4(false); pa4_lo = !((rd32(GPIOA_ISTAT) >> 4) & 1); pa4(true);
        ok = net_ok && pa4_hi && pa4_lo && (rd32(GPIOA_ISTAT) >> 4 & 1) && (rd32(DHCSR) & S_HALT);
    }
    session = ok;
    if (!ok) { spi_pins_release(); nrst(true); }
    printf("{\"kind\":\"halted\",\"success\":%s,\"gpioa_ctl_at_reset\":\"%08lx\",\"pa4_toggle_ok\":%s,\"nrst_held\":%s,\"flash_written\":false}\n",
           ok ? "true" : "false", (unsigned long)am, (pa4_hi && pa4_lo) ? "true" : "false", ok ? "false" : "true");
    swd_release();
}

static void release_mcu(void)
{
    session = false;
    spi_pins_release();
    nrst(true); sleep_ms(2);
    bool ok = attach() && wr32(DEMCR, 0) && wr32(DHCSR, 0xA05F0000u) && wr32(DBG_CTL0, 0);
    swd_release();
    nrst(false);                                      /* pin reset: the factory firmware boots */
    printf("{\"kind\":\"released\",\"debug_cleared\":%s,\"note\":\"factory firmware boots and reconfigures the FPGA from Flash\"}\n", ok ? "true" : "false");
}

static void mem_read(uint32_t a)                  /* read-only diagnostics, e.g. UID 0x1FFFF7AC */
{
    if (!still_halted()) return;
    uint32_t v = rd32(a & ~3u);
    bool ok = net_ok; swd_release();
    printf("{\"kind\":\"mem\",\"addr\":\"%08lx\",\"value\":\"%08lx\",\"ok\":%s}\n", (unsigned long)(a & ~3u), (unsigned long)v, ok ? "true" : "false");
}

static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* FPGA JTAG: "J ..." commands, one JSON line each (pico_jtag/jtag_extra.inc, documented there) */
#include "../pico_jtag/jtag_extra.inc"

static void power_bus_release(void)
{
    jt_release(); session = false; mdio_ready = false;
    spi_pins_release(); swd_release(); nrst(false);
    gpio_set_dir_in_masked(0x3ffu | (3u << 10) | (1u << 28));
}
#include "../pico_jtag/power_extra.inc"

int main(void)
{
    /* JTAG pins GP18..21 start as inputs too, until the first J command (as verified) */
    uint32_t mask = 0x3ffu | (1u << P_DIO) | (1u << P_CLK) | (15u << 18) | (1u << 28);
    gpio_init_mask(mask); gpio_set_dir_in_masked(mask);
    for (unsigned i = 0; i < 30; i++) if (mask & (1u << i)) gpio_disable_pulls(i);
    power_init();
    stdio_init_all(); stdio_set_translate_crlf(&stdio_usb, false);
    static char line[1400]; unsigned n = 0;                /* a 4096-bit JTAG scan is 1024 hex digits */
    static uint8_t data[64];
    for (;;) {
        int c = getchar_timeout_us(1000);
        if (c < 0) continue;
        if (c != '\r' && c != '\n') { if (n < sizeof line - 1) line[n++] = (char)c; else n = sizeof line; continue; }
        if (n >= sizeof line) { n = 0; err("line_too_long"); continue; }
        line[n] = 0; n = 0;
        unsigned long a, b; unsigned ph, pg, rg, val; int k;
        switch (line[0]) {
        case '?':
            printf("{\"kind\":\"rebuild_bridge\",\"version\":\"" VERSION "\",\"storage\":\"" STORAGE "\",\"halted\":%s,\"nrst_low\":%s,\"refused\":%u,"
                   "\"fpga_cs\":\"PA4 via SWD GPIOA_BOP\",\"target_memory_write_supported\":false,"
                   "\"jtag_pins\":{\"tdo\":18,\"tck\":19,\"tms\":20,\"tdi\":21},\"jtag_max_bits\":4096,\"jtag_pause_end\":true,"
                   "\"power_gpio\":14,\"power_active_high\":true}\n",
                   session ? "true" : "false", gpio_get(P_NRST) ? "false" : "true", refused);
            break;
        case 'J': jt_command(line + 1); break;
        case 'Q': power_command(line + 1); break;
        case 'h': halt_prepare(); break;
        case 'z': release_mcu(); break;
        case 'R':
            if (sscanf(line + 1, " %lx %lu", &a, &b) == 2 && a <= 0xFFFF && b >= 1 && b <= 256) fpga_read((uint32_t)a, (unsigned)b);
            else err("read_arguments");
            break;
        case 'W': {
            char *sp; a = strtoul(line + 1, &sp, 16); k = 0;
            while (*sp == ' ') sp++;
            while (sp[0] && sp[1] && k < (int)sizeof data && hexval(sp[0]) >= 0 && hexval(sp[1]) >= 0) { data[k++] = (uint8_t)(hexval(sp[0]) << 4 | hexval(sp[1])); sp += 2; }
            if (k == 0 || *sp || a > 0xFFFF) err("write_arguments"); else fpga_write((uint32_t)a, data, (unsigned)k);
            break; }
        case 'S': fpga_short(0x5A); break;
        case 'V': fpga_short(0x3C); break;
        case 'j':
            k = sscanf(line + 1, "%u %x %x %x", &ph, &pg, &rg, &val);
            if (k >= 3) phy_access(ph, pg, rg, k == 4, k == 4 ? val : 0); else err("phy_arguments");
            break;
        case 'm':
            if (sscanf(line + 1, " %lx", &a) == 1) mem_read((uint32_t)a); else err("mem_arguments");
            break;
        default: err("unknown_command");
        }
    }
}
