/* MRV308_Rebuild - GD25Q32 external SPI Flash (shared SPI0, CS = PA15). */
#ifndef SPIFLASH_H
#define SPIFLASH_H
#include <stdint.h>
#include <stddef.h>

/* The only range this firmware may ever program or erase (docs/02 §2). Everything below
 * 0x300000 belongs to the factory image set and the factory application (0x26A000.. is
 * referenced by it). The guard is enforced in spiflash_program/erase4k, not by callers. */
#define FLASH_WRITABLE_START 0x300000u
#define FLASH_WRITABLE_END   0x400000u

/* partition map (docs/02 §2) */
#define PART_MANIFEST_A  0x300000u
#define PART_MANIFEST_B  0x301000u
#define PART_CONFIG_A    0x302000u
#define PART_CONFIG_B    0x303000u
#define PART_CAL_A       0x304000u
#define PART_CAL_B       0x305000u
#define PART_WEB         0x306000u     /* 40 KiB: {magic "MRW1", len, crc32c} + gzip */
#define PART_FPGA0       0x310000u
#define PART_FPGA1       0x350000u
/* Journal rings. A ring of S sectors holds between (S-2)*16 and (S-1)*16-1 records (the head
 * sector fills while the one after it is kept erased), so the summary ring needs 72
 * sectors for >= 1000 job summaries plus BOOT records (LOG-02; fw/test/test_journal.c J6). */
#define PART_JSUM        0x390000u     /* summary ring 0x390000-0x3D7FFF */
#define JSUM_SECTORS     72u           /* >= 1120 records retained */
#define PART_JDET        0x3D8000u     /* detail ring 0x3D8000-0x3EFFFF */
#define JDET_SECTORS     24u           /* >= 352 records retained */

/* MON-10 error counters since boot, in /api/id mem.err */
enum { SF_ERR_GUARD = 0,  /* program/erase outside 0x300000-0x3FFFFF refused (or bad page/alignment) */
       SF_ERR_WEL,        /* write enable did not latch */
       SF_ERR_TIMEOUT,    /* busy longer than the program/erase limit */
       SF_ERR_VERIFY,     /* record read back different from what was written (store.c) */
       SF_ERR_N };
extern uint32_t spiflash_err[SF_ERR_N];

uint32_t spiflash_jedec(void);        /* expect 0xC84016 for GD25Q32 (VERIFY against the part) */
uint8_t  spiflash_status(unsigned n);  /* status register 1..3 */
int      spiflash_read(uint32_t addr, void *dst, size_t n);
int      spiflash_program(uint32_t addr, const void *src, size_t n);   /* <= 256 B, one page */
int      spiflash_erase4k(uint32_t addr);

#endif
