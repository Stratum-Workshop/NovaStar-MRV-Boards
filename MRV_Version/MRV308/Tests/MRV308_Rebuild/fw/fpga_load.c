/* MRV308_Rebuild - FPGA configuration in Passive Serial mode from external Flash.
 * STATUS: written offline 2026-12-03, not compiled, timing UNVERIFIED.
 *
 * Wiring [V]: PF1 -> nCONFIG (H5), PF0 -> DATA0 (H2), PB4 -> DCLK (H1, shared with PHY MDC).
 * nSTATUS / CONF_DONE are not wired to the MCU, so success is checked afterwards by reading
 * the MAGIC and BUILD_ID registers over SPI (docs/02 §4 step 7).
 *
 * VERIFY before first use, from the factory loader in MCU_V1.1.3.0 (disassembly in
 * Investigation_2026-12-02/analysis) and the Sealion 2000 data sheet PS section:
 *   - bit order within a byte (FPGA_PS_LSB_FIRST)
 *   - nCONFIG low pulse width and the delay from nCONFIG high to the first DCLK
 *   - number of extra DCLK cycles after the last byte (initialisation / user mode)
 *   - whether the factory loader streams the whole .bit (from its ff 00 "XIST ASCII
 *     Bitstream" preamble on, as stored at 0x1100) or skips the text header first
 * Slot layout (host/make_fpga_slot.py): 256-byte "MRS1" slot header, then the HqFPGA .bit
 * byte for byte. The manifest's offset points past that header and its length is the .bit
 * length, so this function streams exactly the .bit and checks its CRC-32C.
 */
#include "fpga_load.h"
#include "hal.h"
#include "spiflash.h"
#include "journal.h"          /* jr_crc32c */
#include "store.h"            /* store_page */

#ifndef FPGA_PS_LSB_FIRST
#define FPGA_PS_LSB_FIRST 1   /* Altera-style PS convention; VERIFY */
#endif
#define NCONFIG_LOW_US     100u
#define NCONFIG_TO_DCLK_US 2000u
#define EXTRA_DCLK         512u

static inline void clock_byte(uint8_t b)
{
    int i;
    for (i = 0; i < 8; i++) {
#if FPGA_PS_LSB_FIRST
        pin_data0((b >> i) & 1);
#else
        pin_data0((b >> (7 - i)) & 1);
#endif
        pin_dclk(1);
        pin_dclk(0);
    }
}

int fpga_load_ps(uint32_t flash_off, uint32_t len, uint32_t *crc_out)
{
    uint8_t *chunk = store_page;             /* the shared page (store.h); its own 256 B buffer
                                                did not fit the SRAM budget (2026-12-04 audit) */
    const size_t chunk_len = sizeof store_page;
    uint32_t done = 0, crc = 0xFFFFFFFFu;
    size_t i, n;
    int k;

    if (len == 0 || len > 0x40000u) return -1;
    pin_dclk(0); pin_data0(0);
    pin_nconfig(0);
    hal_delay_us(NCONFIG_LOW_US);
    pin_nconfig(1);
    hal_delay_us(NCONFIG_TO_DCLK_US);

    while (done < len) {
        n = (len - done > chunk_len) ? chunk_len : (size_t)(len - done);
        if (spiflash_read(flash_off + done, chunk, n)) return -2;
        for (i = 0; i < n; i++) {
            clock_byte(chunk[i]);
            crc ^= chunk[i];                  /* CRC-32C, same polynomial as the journal */
            for (k = 0; k < 8; k++) crc = (crc >> 1) ^ (0x82F63B78u & (0u - (crc & 1u)));
        }
        done += (uint32_t)n;
        hal_wdt_kick();
    }
    pin_data0(1);
    for (i = 0; i < EXTRA_DCLK; i++) { pin_dclk(1); pin_dclk(0); }
    pin_data0(0);
    *crc_out = ~crc;
    return 0;
}
