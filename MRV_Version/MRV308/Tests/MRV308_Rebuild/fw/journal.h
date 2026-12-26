/* MRV308_Rebuild - test journal ring in external Flash (LOG-01..03). Portable C99.
 * STATUS: written offline 2026-12-03, not compiled, not tested.
 *
 * Layout and policy: docs/02 §6. Two independent rings (summaries, detail) of
 * 256-byte records in 4 KiB sectors. A record is valid only if its magic and
 * CRC-32C match, so a torn page program is detected and skipped. One sector
 * ahead of the head is always kept erased; erasing happens when the head
 * ENTERS a sector, never in the job-completion path of the following record.
 */
#ifndef JOURNAL_H
#define JOURNAL_H
#include <stdint.h>
#include <stddef.h>

#define JR_RECORD      256u
#define JR_SECTOR      4096u
#define JR_PER_SECTOR  (JR_SECTOR / JR_RECORD)
#define JR_MAGIC       0x4C4A524Du          /* "MRJL" little-endian */
#define JR_SKIP_SEARCH 32u                  /* consumed (torn/failed) slots tolerated per lookup */

enum { JR_T_JOB_SUMMARY = 1, JR_T_JOB_INTERVALS = 2, JR_T_BOOT = 3, JR_T_CHECKPOINT = 4 };

typedef struct {                             /* first 20 bytes of every record */
    uint32_t magic;
    uint32_t seq;                            /* global, never reused while the ring exists */
    uint32_t boot_id;
    uint16_t type;
    uint16_t len;                            /* payload bytes, <= JR_RECORD - 24 */
    uint32_t reserved;
} jr_hdr_t;                                  /* payload follows, CRC-32C in the last 4 bytes */

typedef struct {                             /* Flash access, provided by the board layer */
    void *user;
    int (*read)(void *user, uint32_t addr, void *dst, size_t n);
    int (*program)(void *user, uint32_t addr, const void *src, size_t n);  /* <= 256 B, page aligned */
    int (*erase4k)(void *user, uint32_t addr);
} jr_flash_t;

typedef struct {
    jr_flash_t f;
    uint32_t base, sectors;                  /* ring range */
    uint32_t head;                           /* next record index to write (0 .. sectors*16-1) */
    uint32_t next_seq;
    uint32_t oldest_seq;                     /* lowest valid seq still stored */
    uint32_t valid_records;
    uint32_t crc_errors_at_mount;            /* torn or corrupted records found while mounting */
} jr_ring_t;

uint32_t jr_crc32c(const void *p, size_t n);
/* running form: c starts at 0xFFFFFFFF; the CRC is ~c after the last piece */
uint32_t jr_crc32c_update(uint32_t c, const void *p, size_t n);

/* Scan the ring, find the head, and ensure the sector ahead is erased.
 * The erase routine refuses any address outside [base, base + sectors*4K). */
int  jr_mount(jr_ring_t *r, const jr_flash_t *f, uint32_t base, uint32_t sectors);
/* Append one record; returns its seq, or 0 on Flash error (then the slot is consumed
 * but the sequence number is not). Every append is read back and compared. */
uint32_t jr_append(jr_ring_t *r, uint16_t type, uint32_t boot_id, const void *payload, uint16_t len);
/* Read the record with sequence number seq into buf (JR_RECORD bytes); 0 = found and valid. */
int  jr_read_seq(jr_ring_t *r, uint32_t seq, uint8_t *buf);

#endif
