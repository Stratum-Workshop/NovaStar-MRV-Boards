/* MRV308_Rebuild - minimal GD32F330G8U6 register definitions (no vendor library).
 * STATUS: written offline 2026-12-03, not compiled.
 *
 * Every definition is tagged:
 *   [V] VERIFIED on this board: read or written successfully through the Pico SWD bridge
 *       (Investigation_2026-12-02: swd_pico_steady_state/registers.json, network_mdio.inc,
 *       telemetry_extra.inc, pico_swd_details.py)
 *   [U] UNVERIFIED: from GD32F3x0 documentation as remembered; check against the
 *       GD32F3x0 User Manual before first use (ARC-01: GigaDevice, NOT STM32).
 */
#ifndef GD32F330_H
#define GD32F330_H
#include <stdint.h>

#define REG32(a) (*(volatile uint32_t *)(a))

/* ---------------- RCU 0x40021000 ---------------- */
#define RCU_BASE        0x40021000u
#define RCU_CTL0        REG32(RCU_BASE + 0x00)   /* [V] factory 0x03009183: IRC8M on, PLL on+stable */
#define RCU_CFG0        REG32(RCU_BASE + 0x04)   /* [V] factory 0x0028800A: IRC8M/2 x12 = 48 MHz, SCS=PLL */
#define RCU_AHBEN       REG32(RCU_BASE + 0x14)   /* [V] factory 0x00460015 */
#define RCU_APB2EN      REG32(RCU_BASE + 0x18)   /* [V] factory 0x00005200 */
#define RCU_APB1EN      REG32(RCU_BASE + 0x1C)   /* [V] factory 0x00000001 */
#define RCU_RSTSCK      REG32(RCU_BASE + 0x24)   /* [V] address; bit meanings [U] */
#define RCU_CFG2        REG32(RCU_BASE + 0x30)   /* [V] factory 0x00000100 (ADCSEL) */

#define RCU_CTL0_PLLEN      (1u << 24)           /* [V] by factory value */
#define RCU_CTL0_PLLSTB     (1u << 25)           /* [V] by factory value */
#define RCU_CFG0_FACTORY    0x0028800Au          /* [V] reproduce the factory clock tree */
#define RCU_AHBEN_PA        (1u << 17)           /* [V] */
#define RCU_AHBEN_PB        (1u << 18)           /* [V] */
#define RCU_AHBEN_PF        (1u << 22)           /* [V] */
#define RCU_APB2EN_ADC      (1u << 9)            /* [V] telemetry_extra.inc */
#define RCU_APB2EN_SPI0     (1u << 12)           /* [V] by factory value */
#define RCU_APB2EN_USART0   (1u << 14)           /* [V] by factory value */
#define RCU_RSTSCK_RSTFC    (1u << 24)           /* [U] clear reset flags */
#define RCU_RSTSCK_EPRSTF   (1u << 26)           /* [U] external pin reset */
#define RCU_RSTSCK_PORRSTF  (1u << 27)           /* [U] power-on reset */
#define RCU_RSTSCK_SWRSTF   (1u << 28)           /* [U] software reset - bootloader uses it, see docs/02 §1.2 */
#define RCU_RSTSCK_FWDGTRSTF (1u << 29)          /* [U] watchdog reset */

/* ---------------- FMC 0x40022000 ---------------- */
#define FMC_WS          REG32(0x40022000u)       /* [U] wait states: WSCNT bits 2:0 */

/* ---------------- GPIO (STM32F0-like layout) ---------------- */
#define GPIOA_BASE      0x48000000u              /* [V] */
#define GPIOB_BASE      0x48000400u              /* [V] */
#define GPIOF_BASE      0x48001400u              /* [V] */
#define GPIO_CTL(p)     REG32((p) + 0x00)        /* [V] 2 bits/pin: 0 in, 1 out, 2 AF, 3 analog */
#define GPIO_OMODE(p)   REG32((p) + 0x04)        /* [V] 1 = open drain */
#define GPIO_OSPD(p)    REG32((p) + 0x08)        /* [U] */
#define GPIO_PUD(p)     REG32((p) + 0x0C)        /* [V] 2 bits/pin: 1 pull-up, 2 pull-down */
#define GPIO_ISTAT(p)   REG32((p) + 0x10)        /* [V] */
#define GPIO_OCTL(p)    REG32((p) + 0x14)        /* [V] */
#define GPIO_BOP(p)     REG32((p) + 0x18)        /* [V] low half set, high half clear */
#define GPIO_AFSEL0(p)  REG32((p) + 0x20)        /* [U] pins 0..7, 4 bits each */
#define GPIO_AFSEL1(p)  REG32((p) + 0x24)        /* [U] pins 8..15 */

/* ---------------- SPI0 0x40013000 ---------------- */
#define SPI0_BASE       0x40013000u
#define SPI0_CTL0       REG32(SPI0_BASE + 0x00)  /* [V] factory 0x347: mode 3, master, PSC /2, SWNSS */
#define SPI0_STAT       REG32(SPI0_BASE + 0x08)  /* [V] address */
#define SPI0_DATA       REG32(SPI0_BASE + 0x0C)  /* [U] */
#define SPI_STAT_RBNE   (1u << 0)                /* [U] */
#define SPI_STAT_TBE    (1u << 1)                /* [U] */
#define SPI_STAT_TRANS  (1u << 7)                /* [U] */
/* CTL0 = CKPH|CKPL|MSTMOD (0x7) | PSC<<3 | SPIEN (0x40) | SWNSS (0x100) | SWNSSEN (0x200).
 * Factory 0x347 decodes exactly this way with PSC=0 ([V]). PSC=2 -> PCLK2/8 = 6 MHz. */
#define SPI0_CTL0_MODE3_DIV8  0x0357u

/* ---------------- USART0 0x40013800 ---------------- */
#define USART0_BASE     0x40013800u
#define USART0_CTL0     REG32(USART0_BASE + 0x00)  /* [V] factory 0x0D: UEN|REN|TEN */
#define USART0_BAUD     REG32(USART0_BASE + 0x0C)  /* [V] factory 0x1A1 = 115200 @ 48 MHz */
#define USART0_STAT     REG32(USART0_BASE + 0x1C)  /* [V] address (factory 0x006000D0) */
#define USART0_RDATA    REG32(USART0_BASE + 0x24)  /* [U] */
#define USART0_TDATA    REG32(USART0_BASE + 0x28)  /* [U] */
#define USART0_INTC     REG32(USART0_BASE + 0x20)  /* [U] interrupt flag clear */
#define USART_STAT_RBNE (1u << 5)                  /* [U] */
#define USART_STAT_ORERR (1u << 3)                 /* [U] overrun */
#define USART_INTC_OREC (1u << 3)                  /* [U] clears ORERR */
#define USART_CTL0_RBNEIE (1u << 5)                /* [U] RX-not-empty (and overrun) interrupt */
#define USART0_IRQn     27u                        /* [U] GD32F3x0 vector 16 + 27 */
#define NVIC_ISER0      REG32(0xE000E100u)         /* Cortex-M4 interrupt set-enable */
#define USART_STAT_TBE  (1u << 7)                  /* [U] (bit set in factory STAT 0xD0) */

/* ---------------- ADC 0x40012400 (sequence [V] from telemetry_extra.inc) ---------------- */
#define ADC_BASE        0x40012400u
#define ADC_STAT        REG32(ADC_BASE + 0x00)   /* [V] bit1 EOC */
#define ADC_CTL0        REG32(ADC_BASE + 0x04)   /* [V] */
#define ADC_CTL1        REG32(ADC_BASE + 0x08)   /* [V] b0 ADCON, b2 CLB, b3 RSTCLB, b17-19 ETSRC, b20 ETERC, b22 SWRCST, b23 TSVREN */
#define ADC_SAMPT0      REG32(ADC_BASE + 0x0C)   /* [V] 0x07ffffff = 239.5 cycles */
#define ADC_SAMPT1      REG32(ADC_BASE + 0x10)   /* [V] 0x3fffffff */
#define ADC_RSQ0        REG32(ADC_BASE + 0x2C)   /* [V] 0 = one conversion */
#define ADC_RSQ1        REG32(ADC_BASE + 0x30)   /* [V] */
#define ADC_RSQ2        REG32(ADC_BASE + 0x34)   /* [V] first channel */
#define ADC_RDATA       REG32(ADC_BASE + 0x4C)   /* [V] */

/* ---------------- FWDGT 0x40003000 ---------------- */
#define FWDGT_CTL       REG32(0x40003000u)       /* [U] keys: 0x5555 unlock, 0xAAAA reload, 0xCCCC start */
#define FWDGT_PSC       REG32(0x40003004u)       /* [U] */
#define FWDGT_RLD       REG32(0x40003008u)       /* [U] */

/* ---------------- debug / core ---------------- */
#define DBG_CTL0        REG32(0xE0042004u)       /* [V] b8 FWDGT_HOLD, b9 WWDGT_HOLD */
#define DEMCR           REG32(0xE000EDFCu)       /* Cortex-M4 */
#define DWT_CTRL        REG32(0xE0001000u)       /* Cortex-M4 */
#define DWT_CYCCNT      REG32(0xE0001004u)
#define SYST_CSR        REG32(0xE000E010u)
#define SYST_RVR        REG32(0xE000E014u)
#define SYST_CVR        REG32(0xE000E018u)
#define SCB_VTOR        REG32(0xE000ED08u)       /* [V] 0x08000D00 after a factory boot */
#define UID_BASE        0x1FFFF7ACu              /* [V] UID96 read here: 32375B0D 01183338 36303736 */
#define DENSITY_REG     REG32(0x1FFFF7E0u)       /* [V] 0x00080040: 64 KiB Flash, 8 KiB SRAM */

#define SYSCLK_HZ       48000000u                /* factory tree, see RCU_CFG0_FACTORY */

#endif
