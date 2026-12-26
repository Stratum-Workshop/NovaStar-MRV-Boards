/* MRV308_Rebuild - board HAL for MRV308 (GD32F330G8U6). STATUS: written offline, not compiled.
 *
 * Pin map (Investigation_2026-12-02: SWD_PICO_REPORT_RU.md, REPORT_RU.md):
 *   PA2  ADC_IN2  board supply sense (divider, uncalibrated)
 *   PA4  out      FPGA SPI chip select -> FPGA P8
 *   PA5  AF0      SPI0 SCK  (FPGA M6, Flash SCK)
 *   PA6  AF0      SPI0 MISO (FPGA N5, Flash SO)
 *   PA7  AF0      SPI0 MOSI (FPGA L6, Flash SI)
 *   PA8  in       J11(2), purpose unknown
 *   PA9  AF1      USART0 TX (J6-6, FPGA N3 - FPGA keeps it as an input)
 *   PA10 AF1      USART0 RX (J6-8, FPGA L4)
 *   PA13/14       SWD
 *   PA15 out      GD25Q32 /CS
 *   PB0  ADC_IN8  J12(2), purpose unknown
 *   PB1  ADC_IN9  RT1 node
 *   PB3  out      GD25Q32 /WP (factory latch 0 = protected)
 *   PB4  out      FPGA DCLK (H1) AND PHY MDC (both PHYs)
 *   PB5  out      PHYRSTB (both PHYs)
 *   PB7  od       PHY MDIO (both PHYs), external/pull-up
 *   PF0  out      FPGA DATA0 (H2)
 *   PF1  out      FPGA nCONFIG (H5)
 */
#ifndef HAL_H
#define HAL_H
#include <stdint.h>
#include <stddef.h>

void     hal_init(void);                 /* clocks (factory 48 MHz tree), SysTick, GPIO, SPI0, USART0 */
uint32_t hal_ms(void);                   /* SysTick milliseconds */
void     hal_delay_us(uint32_t us);
void     hal_delay_cycles(uint32_t n);
uint32_t hal_reset_flags(void);          /* RCU_RSTSCK at boot (then cleared) */
void     hal_uid(uint32_t uid[3]);

void     hal_wdt_start(void);            /* ~4 s */
void     hal_wdt_kick(void);
void     hal_factory_rollback_reset(void);   /* SYSRESETREQ -> bootloader restores the FACTORY package; never returns */

/* CPU load (MON-03): call hal_idle() from the main loop when nothing is pending */
void     hal_idle(void);
uint8_t  hal_cpu_busy_pct(void);         /* busy share of the last full second */
uint32_t hal_stack_free_min(void);       /* bytes never touched since boot (painted stack) */

/* shared SPI0 bus: exactly one chip select may be active */
void     spi_select_fpga(int on);
void     spi_select_flash(int on);
uint8_t  spi_xfer(uint8_t b);
void     spi_write(const uint8_t *p, size_t n);
void     spi_read(uint8_t *p, size_t n);     /* sends 0x00 */

/* plain GPIO used by the FPGA loader, PHY reset and MDIO */
void     pin_phy_reset(int asserted);
void     pin_nconfig(int level);
void     pin_data0(int level);
void     pin_dclk(int level);                 /* PB4: also MDC */
void     pin_mdc(int level);
void     pin_mdio_release(void);              /* open drain: 1 = released */
void     pin_mdio_low(void);
int      pin_mdio_read(void);

/* ADC (MON-06/07/09): mean/min/max over n samples after 4 discarded conversions */
int      adc_sample(unsigned channel, unsigned n, uint16_t *mean, uint16_t *mn, uint16_t *mx);

/* service console on USART0 */
void     uart_putc(char c);
void     uart_puts(const char *s);
int      uart_getc(void);                     /* -1 = none; from the 128-byte RX interrupt ring */
uint32_t uart_rx_overruns(void);              /* bytes lost to a full ring or a hardware overrun */

#endif
