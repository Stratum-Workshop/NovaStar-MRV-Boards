/* MRV308_Rebuild - FPGA SPI register link. STATUS: written offline, not compiled.
 * Protocol (rtl/spi_regs_slave.v): 53 AH AL 00 <data...> read, 45 AH AL <data...> write,
 * 5A snapshot, 3C 00 events. Mode 3, CS = PA4. */
#include "fpga_link.h"
#include "hal.h"

void fpga_read(uint16_t addr, uint8_t *buf, size_t n)
{
    spi_select_fpga(1);
    (void)spi_xfer(0x53); (void)spi_xfer((uint8_t)(addr >> 8)); (void)spi_xfer((uint8_t)addr);
    (void)spi_xfer(0x00);                         /* dummy: the slave prefetches the first byte */
    spi_read(buf, n);
    spi_select_fpga(0);
}

void fpga_write(uint16_t addr, const uint8_t *buf, size_t n)
{
    spi_select_fpga(1);
    (void)spi_xfer(0x45); (void)spi_xfer((uint8_t)(addr >> 8)); (void)spi_xfer((uint8_t)addr);
    spi_write(buf, n);
    spi_select_fpga(0);
}

uint8_t fpga_rd8(uint16_t a) { uint8_t b; fpga_read(a, &b, 1); return b; }
uint16_t fpga_rd16(uint16_t a) { uint8_t b[2]; fpga_read(a, b, 2); return (uint16_t)((b[0] << 8) | b[1]); }
uint32_t fpga_rd32(uint16_t a)
{
    uint8_t b[4]; fpga_read(a, b, 4);
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}
uint64_t fpga_rd64(uint16_t a)
{
    uint8_t b[8]; uint64_t v = 0; int i;
    fpga_read(a, b, 8);
    for (i = 0; i < 8; i++) v = (v << 8) | b[i];
    return v;
}
void fpga_wr8(uint16_t a, uint8_t v) { fpga_write(a, &v, 1); }
void fpga_wr16(uint16_t a, uint16_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; fpga_write(a, b, 2); }
void fpga_wr32(uint16_t a, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    fpga_write(a, b, 4);
}

uint8_t fpga_events(void)
{
    uint8_t e;
    spi_select_fpga(1);
    (void)spi_xfer(0x3C); e = spi_xfer(0x00);
    spi_select_fpga(0);
    return e;
}

void fpga_snapshot(void)
{
    spi_select_fpga(1); (void)spi_xfer(0x5A); spi_select_fpga(0);
}

int fpga_tcp_cmd(unsigned slot, unsigned code)
{
    uint32_t t0 = hal_ms();
    while (fpga_rd8(FR_TCP_CMD_BUSY)) if (hal_ms() - t0 > 5) return -1;
    fpga_wr8(FR_TCP_CMD, (uint8_t)(((slot & 7u) << 3) | (code & 7u)));
    t0 = hal_ms();
    while (fpga_rd8(FR_TCP_CMD_BUSY)) if (hal_ms() - t0 > 5) return -1;
    return 0;
}
