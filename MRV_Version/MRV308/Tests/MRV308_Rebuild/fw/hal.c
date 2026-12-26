/* MRV308_Rebuild - board HAL. STATUS: written offline 2026-12-03, not compiled. See hal.h. */
#include "hal.h"
#include "gd32f330.h"

static volatile uint32_t ms_count;
static uint32_t reset_flags;
static uint32_t idle_acc, idle_last_sec, total_last_sec, sec_start_cyc;
static uint8_t  busy_pct = 100;

/* ------------------------------------------------------------------ clocks / SysTick */
void SysTick_Handler(void)
{
    ms_count++;
    if ((ms_count % 1000u) == 0) {                 /* close the 1 s CPU-load window */
        uint32_t now = DWT_CYCCNT;
        total_last_sec = now - sec_start_cyc;
        idle_last_sec  = idle_acc;
        idle_acc = 0; sec_start_cyc = now;
        busy_pct = (total_last_sec == 0) ? 100 :
                   (uint8_t)(100u - (uint32_t)(((uint64_t)idle_last_sec * 100u) / total_last_sec));
    }
}

static void clock_init(void)
{
    /* Reproduce the factory tree [V]: IRC8M/2 x 12 = 48 MHz, AHB/APB1/APB2 /1, ADC PCLK2/6.
     * PLLMF can only be changed while the PLL is off and not selected. */
    FMC_WS = (FMC_WS & ~7u) | 1u;                   /* [U] 1 wait state for 24..48 MHz */
    if (((RCU_CFG0 >> 2) & 3u) == 2u) {             /* already on PLL (e.g. warm start) */
        RCU_CFG0 &= ~3u;                            /* back to IRC8M */
        while (((RCU_CFG0 >> 2) & 3u) != 0u) { }
    }
    RCU_CTL0 &= ~RCU_CTL0_PLLEN;
    while (RCU_CTL0 & RCU_CTL0_PLLSTB) { }
    RCU_CFG0 = RCU_CFG0_FACTORY & ~0xFu;            /* PLL settings, SCS = IRC8M */
    RCU_CTL0 |= RCU_CTL0_PLLEN;
    while (!(RCU_CTL0 & RCU_CTL0_PLLSTB)) { }
    RCU_CFG0 = (RCU_CFG0_FACTORY & ~0xFu) | 2u;     /* SCS = PLL */
    while (((RCU_CFG0 >> 2) & 3u) != 2u) { }
    RCU_CFG2 = 0x00000100u;                         /* [V] factory value (ADC clock select) */

    DEMCR |= (1u << 24);                            /* DWT for CPU-load accounting */
    DWT_CYCCNT = 0; DWT_CTRL |= 1u;
    SYST_RVR = SYSCLK_HZ / 1000u - 1u;
    SYST_CVR = 0;
    SYST_CSR = 7u;                                  /* core clock, interrupt, enable */
}

uint32_t hal_ms(void) { return ms_count; }

void hal_delay_cycles(uint32_t n)
{
    uint32_t s = DWT_CYCCNT;
    while ((DWT_CYCCNT - s) < n) { }
}

void hal_delay_us(uint32_t us) { hal_delay_cycles(us * (SYSCLK_HZ / 1000000u)); }

uint32_t hal_reset_flags(void) { return reset_flags; }

void hal_uid(uint32_t uid[3])
{
    uid[0] = REG32(UID_BASE); uid[1] = REG32(UID_BASE + 4); uid[2] = REG32(UID_BASE + 8);
}

/* ------------------------------------------------------------------ watchdog */
void hal_wdt_start(void)
{
    DBG_CTL0 |= (1u << 8);                          /* [V] hold FWDGT while a debugger halts the core */
    FWDGT_CTL = 0x5555u; FWDGT_PSC = 4u; FWDGT_RLD = 2500u;   /* [U] IRC40K/64, 2500 -> ~4 s */
    FWDGT_CTL = 0xAAAAu; FWDGT_CTL = 0xCCCCu;
}
void hal_wdt_kick(void) { FWDGT_CTL = 0xAAAAu; }

/* The ONLY software reset in this firmware: the factory bootloader sees SWRSTF and copies
 * the factory package back (docs/02 §5.2). Called from the console's "factory-rollback
 * CONFIRM" alone. Moved here from main.c, where REG32 was not declared. */
void hal_factory_rollback_reset(void)
{
    __asm volatile ("dsb");
    REG32(0xE000ED0Cu) = 0x05FA0004u;               /* AIRCR: VECTKEY | SYSRESETREQ */
    __asm volatile ("dsb");
    for (;;) { }
}

/* ------------------------------------------------------------------ CPU load / stack */
void hal_idle(void)
{
    uint32_t s = DWT_CYCCNT;
    __asm volatile ("wfi");                         /* SysTick wakes us at least every 1 ms */
    idle_acc += DWT_CYCCNT - s;
}
uint8_t hal_cpu_busy_pct(void) { return busy_pct; }

extern uint32_t _sstack_guard, _estack;             /* linker script */
uint32_t hal_stack_free_min(void)
{
    const uint32_t *p = &_sstack_guard;
    while (p < &_estack && *p == 0xA5A5A5A5u) p++;
    return (uint32_t)((uintptr_t)p - (uintptr_t)&_sstack_guard);
}

/* ------------------------------------------------------------------ GPIO */
static void gpio_mode(uint32_t port, unsigned pin, unsigned mode)
{
    GPIO_CTL(port) = (GPIO_CTL(port) & ~(3u << (2 * pin))) | (mode << (2 * pin));
}
static void gpio_pud(uint32_t port, unsigned pin, unsigned pud)
{
    GPIO_PUD(port) = (GPIO_PUD(port) & ~(3u << (2 * pin))) | (pud << (2 * pin));
}
static void gpio_af(uint32_t port, unsigned pin, unsigned af)
{
    if (pin < 8) GPIO_AFSEL0(port) = (GPIO_AFSEL0(port) & ~(15u << (4 * pin))) | (af << (4 * pin));
    else GPIO_AFSEL1(port) = (GPIO_AFSEL1(port) & ~(15u << (4 * (pin - 8)))) | (af << (4 * (pin - 8)));
}
static inline void gpio_set(uint32_t port, unsigned pin, int v)
{
    GPIO_BOP(port) = v ? (1u << pin) : (1u << (pin + 16));
}

static void gpio_init(void)
{
    RCU_AHBEN |= RCU_AHBEN_PA | RCU_AHBEN_PB | RCU_AHBEN_PF;
    /* chip selects high before they become outputs */
    gpio_set(GPIOA_BASE, 4, 1);  gpio_pud(GPIOA_BASE, 4, 1);  gpio_mode(GPIOA_BASE, 4, 1);
    gpio_set(GPIOA_BASE, 15, 1); gpio_pud(GPIOA_BASE, 15, 1); gpio_mode(GPIOA_BASE, 15, 1);
    /* SPI0 PA5/6/7 AF0, USART0 PA9/10 AF1 (as the factory firmware) */
    gpio_af(GPIOA_BASE, 5, 0); gpio_af(GPIOA_BASE, 6, 0); gpio_af(GPIOA_BASE, 7, 0);
    gpio_pud(GPIOA_BASE, 5, 1); gpio_pud(GPIOA_BASE, 6, 1); gpio_pud(GPIOA_BASE, 7, 1);
    gpio_mode(GPIOA_BASE, 5, 2); gpio_mode(GPIOA_BASE, 6, 2); gpio_mode(GPIOA_BASE, 7, 2);
    gpio_af(GPIOA_BASE, 9, 1); gpio_af(GPIOA_BASE, 10, 1);
    gpio_mode(GPIOA_BASE, 9, 2); gpio_mode(GPIOA_BASE, 10, 2);
    /* analog inputs */
    gpio_mode(GPIOA_BASE, 2, 3); gpio_mode(GPIOB_BASE, 0, 3); gpio_mode(GPIOB_BASE, 1, 3);
    /* Flash /WP: keep the factory level (0). Data writes are not affected by /WP unless the
     * status-register protection bits are set; docs/02 §2 step 3 checks them. */
    gpio_set(GPIOB_BASE, 3, 0); gpio_mode(GPIOB_BASE, 3, 1);
    /* PB4 DCLK/MDC low, PB5 PHYRSTB high (PHYs running), PB7 MDIO open drain released */
    gpio_set(GPIOB_BASE, 4, 0); gpio_mode(GPIOB_BASE, 4, 1);
    gpio_set(GPIOB_BASE, 5, 1); gpio_mode(GPIOB_BASE, 5, 1);
    gpio_set(GPIOB_BASE, 7, 1); GPIO_OMODE(GPIOB_BASE) |= (1u << 7);
    gpio_pud(GPIOB_BASE, 7, 1); gpio_mode(GPIOB_BASE, 7, 1);      /* [V] same as network_mdio.inc */
    /* FPGA configuration pins: nCONFIG high (no reconfiguration), DATA0 low */
    gpio_set(GPIOF_BASE, 1, 1); gpio_mode(GPIOF_BASE, 1, 1);
    gpio_set(GPIOF_BASE, 0, 0); gpio_mode(GPIOF_BASE, 0, 1);
}

void pin_phy_reset(int asserted) { gpio_set(GPIOB_BASE, 5, !asserted); }
void pin_nconfig(int level)      { gpio_set(GPIOF_BASE, 1, level); }
void pin_data0(int level)        { gpio_set(GPIOF_BASE, 0, level); }
void pin_dclk(int level)         { gpio_set(GPIOB_BASE, 4, level); }
void pin_mdc(int level)          { gpio_set(GPIOB_BASE, 4, level); }
void pin_mdio_release(void)      { gpio_set(GPIOB_BASE, 7, 1); }
void pin_mdio_low(void)          { gpio_set(GPIOB_BASE, 7, 0); }
int  pin_mdio_read(void)         { return (GPIO_ISTAT(GPIOB_BASE) >> 7) & 1; }

/* ------------------------------------------------------------------ SPI0 */
static void spi_init(void)
{
    RCU_APB2EN |= RCU_APB2EN_SPI0;
    SPI0_CTL0 = SPI0_CTL0_MODE3_DIV8;               /* 6 MHz: inside the FPGA slave's 10.5 MHz limit */
}
void spi_select_fpga(int on)
{
    if (on) gpio_set(GPIOA_BASE, 15, 1);            /* never both */
    gpio_set(GPIOA_BASE, 4, !on);
}
void spi_select_flash(int on)
{
    if (on) gpio_set(GPIOA_BASE, 4, 1);
    gpio_set(GPIOA_BASE, 15, !on);
}
uint8_t spi_xfer(uint8_t b)
{
    while (!(SPI0_STAT & SPI_STAT_TBE)) { }
    *(volatile uint8_t *)&SPI0_DATA = b;            /* [U] 8-bit access for 8-bit frames */
    while (!(SPI0_STAT & SPI_STAT_RBNE)) { }
    return *(volatile uint8_t *)&SPI0_DATA;
}
void spi_write(const uint8_t *p, size_t n) { while (n--) (void)spi_xfer(*p++); }
void spi_read(uint8_t *p, size_t n)        { while (n--) *p++ = spi_xfer(0x00); }

/* ------------------------------------------------------------------ ADC ([V] sequence) */
static int adc_ready;
static int adc_wait_clear(uint32_t mask)
{
    for (int i = 0; i < 100; i++) { if (!(ADC_CTL1 & mask)) return 0; hal_delay_us(10); }
    return -1;
}
static int adc_init(void)
{
    RCU_APB2EN |= RCU_APB2EN_ADC;
    ADC_CTL0 = 0;
    ADC_CTL1 = 1u | (1u << 23);                     /* ADCON, temperature/VREFINT on */
    hal_delay_us(2000);
    ADC_CTL1 = 1u | (1u << 23) | 8u;  if (adc_wait_clear(8)) return -1;   /* reset calibration */
    ADC_CTL1 = 1u | (1u << 23) | 4u;  if (adc_wait_clear(4)) return -1;   /* calibrate */
    ADC_SAMPT0 = 0x07FFFFFFu; ADC_SAMPT1 = 0x3FFFFFFFu;                    /* 239.5 cycles */
    ADC_RSQ0 = 0; ADC_RSQ1 = 0;
    adc_ready = 1;
    return 0;
}
int adc_sample(unsigned ch, unsigned n, uint16_t *mean, uint16_t *mn, uint16_t *mx)
{
    const uint32_t ctl = 1u | (1u << 23) | (7u << 17) | (1u << 20);        /* software trigger */
    uint32_t sum = 0, lo = 4095, hi = 0;
    unsigned j, k;
    if (!adc_ready && adc_init() != 0) return -1;
    ADC_RSQ2 = ch;
    for (j = 0; j < n + 4; j++) {
        (void)ADC_RDATA; ADC_STAT = 0;
        ADC_CTL1 = ctl | (1u << 22);
        for (k = 0; k < 1000 && !(ADC_STAT & 2u); k++) { }
        if (!(ADC_STAT & 2u)) return -2;                                   /* acquisition fault */
        if (j >= 4) {
            uint32_t v = ADC_RDATA & 4095u;
            sum += v; if (v < lo) lo = v; if (v > hi) hi = v;
        }
    }
    *mean = (uint16_t)((sum + n / 2) / n); *mn = (uint16_t)lo; *mx = (uint16_t)hi;
    return 0;
}

/* ------------------------------------------------------------------ USART0 */
static void uart_init(void)
{
    RCU_APB2EN |= RCU_APB2EN_USART0;
    USART0_CTL0 = 0;
    USART0_BAUD = 0x1A1u;                           /* [V] 115200 @ 48 MHz */
    USART0_CTL0 = 0x0Du | USART_CTL0_RBNEIE;        /* [V] UEN | REN | TEN, + RX interrupt [U] */
    NVIC_ISER0 = 1u << USART0_IRQn;
}
void uart_putc(char c)
{
    while (!(USART0_STAT & USART_STAT_TBE)) { }
    USART0_TDATA = (uint8_t)c;
}
void uart_puts(const char *s) { while (*s) uart_putc(*s++); }

/* RX is interrupt driven into a 128-byte ring (2026-12-05, MON-04): the main loop reads one
 * byte per pass (about 1 ms), but a pasted line or the Pico heartbeat arrives at 11.5 bytes/ms
 * and used to overrun the single data register. On ring overflow the newest bytes are dropped
 * and counted (uart_rx_overruns). A line that lost bytes this way is not detected as such, so
 * the Pico heartbeat is validated field by field (fw/pico.c) and commands stay short. */
static volatile uint8_t rxq[128];
static volatile uint8_t rx_w, rx_r;
static volatile uint32_t rx_overrun;
void USART0_IRQHandler(void)
{
    while (USART0_STAT & USART_STAT_RBNE) {
        uint8_t b = (uint8_t)USART0_RDATA, nw = (uint8_t)((rx_w + 1u) & 127u);
        if (nw != rx_r) { rxq[rx_w] = b; rx_w = nw; } else rx_overrun++;
    }
    if (USART0_STAT & USART_STAT_ORERR) { USART0_INTC = USART_INTC_OREC; rx_overrun++; }
}
int uart_getc(void)
{
    int c;
    if (rx_r == rx_w) return -1;
    c = rxq[rx_r]; rx_r = (uint8_t)((rx_r + 1u) & 127u);
    return c;
}
uint32_t uart_rx_overruns(void) { return rx_overrun; }

/* ------------------------------------------------------------------ init */
void hal_init(void)
{
    reset_flags = RCU_RSTSCK;
    RCU_RSTSCK |= RCU_RSTSCK_RSTFC;                 /* [U] clear for the next boot */
    clock_init();
    gpio_init();
    spi_init();
    uart_init();
}
