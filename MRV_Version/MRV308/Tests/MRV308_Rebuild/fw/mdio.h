/* MRV308_Rebuild - PHY management (RTL8211F). See mdio.c. */
#ifndef MDIO_H
#define MDIO_H
#include <stdint.h>

#define PHY_ADDR_PORT1 2u                       /* first RJ, U6 [V] */
#define PHY_ADDR_PORT2 3u

typedef struct { uint16_t raw; uint8_t link, full_duplex, speed; } phy_status_t;

int  mdio_read(unsigned phy, unsigned reg, uint16_t *val);   /* 0 ok, -1 no turnaround ack */
void mdio_write(unsigned phy, unsigned reg, uint16_t val);
int  mdio_paged_read(unsigned phy, unsigned page, unsigned reg, uint16_t *val);
int  mdio_paged_write(unsigned phy, unsigned page, unsigned reg, uint16_t val);  /* with read-back */
int  phy_check_id(unsigned phy);               /* 0 = 0x001C/0xC916 */
int  phy_clkout_25mhz(unsigned phy);           /* 0 = CLKOUT enabled at 25 MHz */
int  phy_set_delays(unsigned phy, uint16_t tx_reg, uint16_t rx_reg);   /* D08:11, D08:15 */
int  phy_status(unsigned phy, phy_status_t *st);                        /* A43:1A */

#endif
