/* MRV308_Rebuild - journal ring. See journal.h.
 * SRAM (2026-12-04 audit: the GD32 link failed its 1.5 KiB stack ASSERT): record checks and
 * write read-backs stream the Flash in 32-byte pieces instead of holding a second and third
 * 256-byte copy (advance() b[], jr_append() chk[], jr_mount() buf[] on the stack). */
#include "journal.h"
#include <string.h>

#define PIECE 32u

uint32_t jr_crc32c_update(uint32_t c, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    int k;
    while (n--) {
        c ^= *b++;
        for (k = 0; k < 8; k++) c = (c >> 1) ^ (0x82F63B78u & (0u - (c & 1u)));
    }
    return c;
}

uint32_t jr_crc32c(const void *p, size_t n) { return ~jr_crc32c_update(0xFFFFFFFFu, p, n); }

static uint32_t rec_addr(const jr_ring_t *r, uint32_t idx) { return r->base + idx * JR_RECORD; }
static uint32_t total(const jr_ring_t *r) { return r->sectors * JR_PER_SECTOR; }

/* returns 1 if valid, 0 if erased (all FF header), -1 if corrupt */
static int load(jr_ring_t *r, uint32_t idx, uint8_t *buf)
{
    const jr_hdr_t *h = (const jr_hdr_t *)buf;
    uint32_t crc;
    if (r->f.read(r->f.user, rec_addr(r, idx), buf, JR_RECORD) != 0) return -1;
    if (h->magic == 0xFFFFFFFFu && h->seq == 0xFFFFFFFFu) return 0;
    if (h->magic != JR_MAGIC || h->len > JR_RECORD - 24u) return -1;
    memcpy(&crc, &buf[JR_RECORD - 4], 4);
    return crc == jr_crc32c(buf, JR_RECORD - 4) ? 1 : -1;
}

/* load() without a record buffer: the header into *h, the CRC streamed. Same result codes. */
static int check(jr_ring_t *r, uint32_t idx, jr_hdr_t *h)
{
    uint8_t b[PIECE];
    uint32_t a = rec_addr(r, idx), off, c, crc;
    if (r->f.read(r->f.user, a, b, PIECE) != 0) return -1;
    memcpy(h, b, sizeof *h);
    if (h->magic == 0xFFFFFFFFu && h->seq == 0xFFFFFFFFu) return 0;
    if (h->magic != JR_MAGIC || h->len > JR_RECORD - 24u) return -1;
    c = jr_crc32c_update(0xFFFFFFFFu, b, PIECE);
    for (off = PIECE; off < JR_RECORD - PIECE; off += PIECE) {
        if (r->f.read(r->f.user, a + off, b, PIECE) != 0) return -1;
        c = jr_crc32c_update(c, b, PIECE);
    }
    if (r->f.read(r->f.user, a + JR_RECORD - PIECE, b, PIECE) != 0) return -1;
    c = jr_crc32c_update(c, b, PIECE - 4u);
    memcpy(&crc, b + PIECE - 4u, 4);
    return crc == ~c ? 1 : -1;
}

/* the record slot at idx holds exactly ref[0..JR_RECORD-1] */
static int same(jr_ring_t *r, uint32_t idx, const uint8_t *ref)
{
    uint8_t b[PIECE];
    uint32_t off;
    for (off = 0; off < JR_RECORD; off += PIECE)
        if (r->f.read(r->f.user, rec_addr(r, idx) + off, b, PIECE) != 0 || memcmp(b, ref + off, PIECE) != 0) return 0;
    return 1;
}

static int erase_sector(jr_ring_t *r, uint32_t sector)
{
    uint32_t a = r->base + sector * JR_SECTOR;
    if (sector >= r->sectors) return -1;                   /* never outside the ring */
    return r->f.erase4k(r->f.user, a);
}

/* every record slot of the sector reads as erased (an erase cut by power loss can leave
 * the first slot FF and later ones not, so the first header alone is not enough) */
static int sector_erased(jr_ring_t *r, uint32_t sector)
{
    uint8_t b[PIECE];
    uint32_t off, k, a = r->base + sector * JR_SECTOR;
    for (off = 0; off < JR_SECTOR; off += PIECE) {
        if (r->f.read(r->f.user, a + off, b, PIECE) != 0) return 0;
        for (k = 0; k < PIECE; k++) if (b[k] != 0xFF) return 0;
    }
    return 1;
}

/* move the head to the next slot; entering a sector erases the one after it */
static int advance(jr_ring_t *r)
{
    uint32_t next = (r->head + 1u) % total(r);
    if (next % JR_PER_SECTOR == 0) {
        /* head enters a new sector, which is already erased; erase the one after it.
         * This erase (tens of ms) happens after the record before it is durable. The valid
         * records it held are counted first (16 header reads), so valid_records and
         * oldest_seq stay exact; before the ring has wrapped that sector is empty. */
        jr_hdr_t h;
        uint32_t ahead = (next / JR_PER_SECTOR + 1u) % r->sectors, i, lost = 0, newest = 0;
        for (i = 0; i < JR_PER_SECTOR; i++)
            if (check(r, ahead * JR_PER_SECTOR + i, &h) == 1) {
                lost++;
                if (!newest || (int32_t)(h.seq - newest) > 0) newest = h.seq;
            }
        if (erase_sector(r, ahead) != 0) return -1;
        r->valid_records = r->valid_records > lost ? r->valid_records - lost : 0;
        if (lost && (int32_t)(newest + 1u - r->oldest_seq) > 0) r->oldest_seq = newest + 1u;   /* records are in seq order */
    }
    r->head = next;
    return 0;
}

int jr_mount(jr_ring_t *r, const jr_flash_t *f, uint32_t base, uint32_t sectors)
{
    jr_hdr_t hdr;
    const jr_hdr_t *h = &hdr;
    uint32_t s, i, best_seq = 0, best_idx = 0, found = 0, min_seq = 0xFFFFFFFFu;
    int v;

    memset(r, 0, sizeof *r);
    r->f = *f; r->base = base; r->sectors = sectors;

    /* Pass 1: every record (sectors*16 reads; ~1600 for the summary ring, <1 s at 10 MHz). */
    for (s = 0; s < sectors; s++) {
        for (i = 0; i < JR_PER_SECTOR; i++) {
            uint32_t idx = s * JR_PER_SECTOR + i;
            v = check(r, idx, &hdr);
            if (v < 0) { r->crc_errors_at_mount++; continue; }
            if (v == 0) continue;
            r->valid_records++;
            if (!found || (int32_t)(h->seq - best_seq) > 0) { best_seq = h->seq; best_idx = idx; }
            if ((int32_t)(h->seq - min_seq) < 0 || min_seq == 0xFFFFFFFFu) min_seq = h->seq;
            found = 1;
        }
    }
    r->next_seq = found ? best_seq + 1u : 1u;
    r->oldest_seq = found ? min_seq : 0;
    /* Head = first slot after the newest valid record. A torn record after it is
     * skipped (that slot is consumed: Flash cannot be reprogrammed without erase). */
    r->head = found ? (best_idx + 1u) % total(r) : 0;
    while (1) {
        v = check(r, r->head, &hdr);
        if (v == 0) break;                                /* erased slot: write here */
        if ((r->head % JR_PER_SECTOR) != 0) {
            /* non-erased slot inside the head sector (torn write): skip it. Never erase
             * here - that sector also holds the newest valid records. */
            r->head = (r->head + 1u) % total(r);
            continue;
        }
        /* head is at a sector start that is not erased: erase it now (mount, not job path) */
        if (erase_sector(r, r->head / JR_PER_SECTOR) != 0) return -1;
        break;
    }
    /* keep the next sector erased as well (fully: see sector_erased) */
    s = (r->head / JR_PER_SECTOR + 1u) % sectors;
    if (!sector_erased(r, s) && erase_sector(r, s) != 0) return -1;
    return 0;
}

uint32_t jr_append(jr_ring_t *r, uint16_t type, uint32_t boot_id, const void *payload, uint16_t len)
{
    static uint8_t buf[JR_RECORD];                 /* static: the 8 KiB SRAM stack budget (single-threaded) */
    jr_hdr_t *h = (jr_hdr_t *)buf;
    uint32_t crc, seq;
    int prog;

    if (len > JR_RECORD - 24u) return 0;
    memset(buf, 0xFF, sizeof buf);
    h->magic = JR_MAGIC; h->seq = seq = r->next_seq; h->boot_id = boot_id;
    h->type = type; h->len = len; h->reserved = 0;
    memcpy(&buf[sizeof(jr_hdr_t)], payload, len);
    crc = jr_crc32c(buf, JR_RECORD - 4);
    memcpy(&buf[JR_RECORD - 4], &crc, 4);
    prog = r->f.program(r->f.user, rec_addr(r, r->head), buf, JR_RECORD);
    /* Read back: a program that failed or only partly took effect must not be reported
     * as written. Either way the slot is consumed - NOR Flash cannot be programmed twice
     * without an erase, and a second record over partial data would be silently corrupt.
     * The sequence number is not consumed, so seq stays gap-free over valid records. */
    if (prog != 0 || !same(r, r->head, buf)) {
        (void)advance(r);
        return 0;
    }
    r->next_seq++;
    r->valid_records++;
    if (r->oldest_seq == 0) r->oldest_seq = seq;           /* first record of an empty ring */
    if (advance(r) != 0) return 0;
    return seq;
}

int jr_read_seq(jr_ring_t *r, uint32_t seq, uint8_t *buf)
{
    /* Records are written in seq order, normally at consecutive slots, so seq maps to a
     * slot counted back from the head. A slot consumed by a torn or failed write shifts
     * every OLDER record one further back, so search back up to JR_SKIP_SEARCH slots;
     * the stored seq confirms the match. */
    uint32_t back = r->next_seq - seq;                     /* 1 = newest */
    uint32_t k;
    const jr_hdr_t *h = (const jr_hdr_t *)buf;
    if (back == 0 || back > total(r)) return -1;
    for (k = 0; k <= JR_SKIP_SEARCH && back + k <= total(r); k++) {
        uint32_t idx = (r->head + total(r) - back - k) % total(r);
        int v = load(r, idx, buf);
        if (v == 1 && h->seq == seq) return 0;
        if (v == 1 && (int32_t)(h->seq - seq) < 0) return -1;   /* already older: not stored */
    }
    return -1;
}
