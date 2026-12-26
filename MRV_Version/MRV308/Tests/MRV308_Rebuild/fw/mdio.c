/* MRV308_Rebuild - PHY management over bit-banged MDIO (PB4 MDC, PB7 MDIO open drain).
 * STATUS: written offline 2026-12-03, not compiled.
 *
 * The frame sequences are ported from the Pico bridge code that worked on this board
 * (bridge_sources/network_mdio.inc, pico_bridge/bridge.c): 32-bit preamble, C22 read with
 * one turnaround sample, C22 write. RTL8211F registers used and verified there:
 *   reg 2/3 PHY ID (0x001C / 0xC916), reg 31 page select,
 *   page 0xA43 reg 0x19 clock control (CLKOUT 25 MHz when (v & 0x801) == 1),
 *   page 0xA43 reg 0x1A PHY status (0x382C = link, 1000 Mbit/s, full duplex),
 *   page 0xD08 reg 0x11 TX delay, reg 0x15 RX delay.
 * MDC is kept <= ~2 MHz with explicit delays (the bridge was slower still).
 * NOTE: PB4 is also the FPGA DCLK; MDIO must never run during FPGA configuration. */
#include "mdio.h"
#include "hal.h"

#define HALF_CYCLES 12u                        /* ~250 ns at 48 MHz per half period */

static void levels(int c, int d)
{
    if (d) pin_mdio_release(); else pin_mdio_low();
    pin_mdc(c);
    hal_delay_cycles(HALF_CYCLES);
}
static void out_bit(int b) { levels(0, b); levels(1, b); levels(0, b); }
static int  in_bit(void)
{
    int v;
    levels(0, 1); levels(1, 1);
    v = pin_mdio_read();
    levels(0, 1);
    return v;
}
static void bits(uint32_t v, unsigned n) { while (n) { n--; out_bit((int)((v >> n) & 1u)); } }

int mdio_read(unsigned phy, unsigned reg, uint16_t *val)
{
    unsigned i; uint16_t v = 0; int ta;
    bits(0xFFFFFFFFu, 32); bits(1, 2); bits(2, 2); bits(phy, 5); bits(reg, 5);
    levels(0, 1);
    ta = in_bit();                             /* PHY drives 0 when it answers */
    for (i = 0; i < 16; i++) v = (uint16_t)((v << 1) | (uint16_t)in_bit());
    (void)in_bit(); (void)in_bit();
    *val = v;
    return ta ? -1 : 0;
}

void mdio_write(unsigned phy, unsigned reg, uint16_t val)
{
    bits(0xFFFFFFFFu, 32); bits(1, 2); bits(1, 2); bits(phy, 5); bits(reg, 5);
    bits(2, 2); bits(val, 16);
    (void)in_bit(); (void)in_bit();
}

int mdio_paged_read(unsigned phy, unsigned page, unsigned reg, uint16_t *val)
{
    uint16_t old; int r;
    if (mdio_read(phy, 31, &old)) return -1;
    mdio_write(phy, 31, (uint16_t)page);
    r = mdio_read(phy, reg, val);
    mdio_write(phy, 31, old);
    return r;
}

int mdio_paged_write(unsigned phy, unsigned page, unsigned reg, uint16_t val)
{
    uint16_t old, back; int r;
    if (mdio_read(phy, 31, &old)) return -1;
    mdio_write(phy, 31, (uint16_t)page);
    mdio_write(phy, reg, val);
    r = mdio_read(phy, reg, &back);
    mdio_write(phy, 31, old);
    return (r == 0 && back == val) ? 0 : -1;  /* read back (NET-03) */
}

int phy_check_id(unsigned phy)
{
    uint16_t id1, id2;
    if (mdio_read(phy, 2, &id1) || mdio_read(phy, 3, &id2)) return -1;
    return (id1 == 0x001C && id2 == 0xC916) ? 0 : -2;
}

int phy_clkout_25mhz(unsigned phy)
{
    uint16_t v;
    if (mdio_paged_read(phy, 0xA43, 0x19, &v)) return -1;
    return ((v & 0x801u) == 1u) ? 0 : -2;
}

int phy_set_delays(unsigned phy, uint16_t tx_reg, uint16_t rx_reg)
{
    if (mdio_paged_write(phy, 0xD08, 0x11, tx_reg)) return -1;
    if (mdio_paged_write(phy, 0xD08, 0x15, rx_reg)) return -2;
    return 0;
}

int phy_status(unsigned phy, phy_status_t *st)
{
    uint16_t v;
    if (mdio_paged_read(phy, 0xA43, 0x1A, &v)) return -1;
    st->raw = v;
    st->link = (v >> 2) & 1u;
    st->full_duplex = (v >> 3) & 1u;
    st->speed = (v >> 4) & 3u;                /* 0 = 10, 1 = 100, 2 = 1000 */
    return 0;
}
