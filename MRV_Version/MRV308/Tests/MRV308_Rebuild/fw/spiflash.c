/* MRV308_Rebuild - GD25Q32 driver. STATUS: written offline 2026-12-03, not compiled.
 * Standard SPI NOR commands (03 read, 06 WREN, 02 page program, 20 4K erase, 05/35/15
 * status, 9F JEDEC). Timing limits are conservative placeholders: take the real ones from
 * the GD25Q32 data sheet (not in Documents/). The JEDEC read and both full dumps of this
 * chip were done earlier by the Pico flash reader with the same command set. */
#include "spiflash.h"
#include "hal.h"

#define PROGRAM_TIMEOUT_MS 10u
#define ERASE_TIMEOUT_MS   600u

static int in_writable(uint32_t a, size_t n)
{
    return a >= FLASH_WRITABLE_START && a + n <= FLASH_WRITABLE_END && a + n >= a;
}

static void cmd_addr(uint8_t cmd, uint32_t a)
{
    (void)spi_xfer(cmd);
    (void)spi_xfer((uint8_t)(a >> 16)); (void)spi_xfer((uint8_t)(a >> 8)); (void)spi_xfer((uint8_t)a);
}

uint32_t spiflash_jedec(void)
{
    uint8_t b[3];
    spi_select_flash(1); (void)spi_xfer(0x9F); spi_read(b, 3); spi_select_flash(0);
    return ((uint32_t)b[0] << 16) | ((uint32_t)b[1] << 8) | b[2];
}

uint8_t spiflash_status(unsigned n)
{
    static const uint8_t cmd[3] = { 0x05, 0x35, 0x15 };
    uint8_t s;
    spi_select_flash(1); (void)spi_xfer(cmd[(n - 1) % 3]); s = spi_xfer(0); spi_select_flash(0);
    return s;
}

static int wait_ready(uint32_t timeout_ms)
{
    uint32_t t0 = hal_ms();
    while (spiflash_status(1) & 1u) {
        if (hal_ms() - t0 > timeout_ms) return -1;
        hal_wdt_kick();
    }
    return 0;
}

static void write_enable(void)
{
    spi_select_flash(1); (void)spi_xfer(0x06); spi_select_flash(0);
}

int spiflash_read(uint32_t addr, void *dst, size_t n)
{
    if (addr + n > 0x400000u) return -1;
    spi_select_flash(1); cmd_addr(0x03, addr); spi_read((uint8_t *)dst, n); spi_select_flash(0);
    return 0;
}

uint32_t spiflash_err[SF_ERR_N];

int spiflash_program(uint32_t addr, const void *src, size_t n)
{
    if (n == 0 || n > 256 || ((addr & 0xFFu) + n) > 256u) { spiflash_err[SF_ERR_GUARD]++; return -1; }  /* one page only */
    if (!in_writable(addr, n)) { spiflash_err[SF_ERR_GUARD]++; return -2; }                            /* factory areas: never */
    write_enable();
    if (!(spiflash_status(1) & 2u)) { spiflash_err[SF_ERR_WEL]++; return -3; }                         /* WEL not set */
    spi_select_flash(1); cmd_addr(0x02, addr); spi_write((const uint8_t *)src, n); spi_select_flash(0);
    if (wait_ready(PROGRAM_TIMEOUT_MS)) { spiflash_err[SF_ERR_TIMEOUT]++; return -1; }
    return 0;
}

int spiflash_erase4k(uint32_t addr)
{
    if ((addr & 0xFFFu) != 0 || !in_writable(addr, 4096)) { spiflash_err[SF_ERR_GUARD]++; return -2; }
    write_enable();
    if (!(spiflash_status(1) & 2u)) { spiflash_err[SF_ERR_WEL]++; return -3; }
    spi_select_flash(1); cmd_addr(0x20, addr); spi_select_flash(0);
    if (wait_ready(ERASE_TIMEOUT_MS)) { spiflash_err[SF_ERR_TIMEOUT]++; return -1; }
    return 0;
}
