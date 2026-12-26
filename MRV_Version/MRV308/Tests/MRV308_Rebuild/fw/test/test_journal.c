/* MRV308_Rebuild - host unit tests for fw/journal.c (test plan L-2/L-3 groundwork, LOG-02/03).
 * STATUS: written offline 2026-12-04, not compiled, not run. Plain C99:
 *   gcc -std=c99 -Wall -Wextra -O1 -I.. test_journal.c ../journal.c -o test_journal && ./test_journal
 *
 * Flash model: a RAM image of NOR Flash. program() can only clear bits (new = old & data),
 * must stay inside one 256-byte page, and erase4k() sets a 4 KiB sector to FF. The ring
 * sits between two guard sectors; any program or erase outside the ring is counted as a
 * violation. Faults can be injected: a program cut after N bytes (power loss), a program that
 * reports an error, a program that silently writes nothing, and an erase cut halfway.
 *
 *  J1  CRC-32C check value
 *  J2  mount of an erased ring              J3  mount of a ring full of garbage
 *  J4  append / read round trip, bounds     J5  remount continuity
 *  J6  long run on 8 sectors: erased sector always ahead, retention between (S-2)*16 and
 *      (S-1)*16-1, record count and oldest seq exact, never an access outside the ring
 *  J7  remount after wrapping               J8  torn record (power cut mid-program)
 *  J9  program error and silent program failure: slot consumed, seq not, older records
 *      still readable (gap search)          J10 erase cut by power loss is repaired at mount
 *  J11 oversize payload refused             J12 erase wear even across sectors
 *  J13 the real summary ring (72 sectors) keeps >= 1120 records, the detail ring (24) >= 352 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include "journal.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* --------------------------------------------------------------------- Flash model */
#define MAX_SECTORS 72u
#define GUARD       JR_SECTOR
#define BASE        (0x390000u)                 /* addresses as on the board */
static uint8_t  img[GUARD + MAX_SECTORS * JR_SECTOR + GUARD];
static uint32_t ring_sectors;
static unsigned violations, erases[MAX_SECTORS], programs;
static int      cut_after = -1;                 /* program: write only this many bytes */
static int      prog_error, prog_silent;        /* program: return -1 / write nothing but return 0 */
static int      erase_cut;                      /* erase: only the first half becomes FF */

static int in_ring(uint32_t a, size_t n) { return a >= BASE && a + n <= BASE + ring_sectors * JR_SECTOR; }
static uint8_t *at(uint32_t a) { return &img[GUARD + (a - BASE)]; }

static int m_read(void *u, uint32_t a, void *d, size_t n)
{
    (void)u;
    if (a < BASE - GUARD || a + n > BASE + MAX_SECTORS * JR_SECTOR + GUARD) return -1;
    memcpy(d, &img[a - (BASE - GUARD)], n);
    return 0;
}
static int m_program(void *u, uint32_t a, const void *s, size_t n)
{
    const uint8_t *p = (const uint8_t *)s; size_t i, k = n;
    (void)u;
    if (!in_ring(a, n) || n > 256 || (a % 256) + n > 256) { violations++; return -1; }
    programs++;
    if (prog_error) return -1;
    if (prog_silent) return 0;
    if (cut_after >= 0 && (size_t)cut_after < n) k = (size_t)cut_after;
    for (i = 0; i < k; i++) at(a)[i] &= p[i];
    return 0;
}
static int m_erase(void *u, uint32_t a)
{
    (void)u;
    if (!in_ring(a, JR_SECTOR) || (a % JR_SECTOR)) { violations++; return -1; }
    erases[(a - BASE) / JR_SECTOR]++;
    memset(at(a), 0xFF, erase_cut ? JR_SECTOR / 2 : JR_SECTOR);
    return 0;
}
static const jr_flash_t F = { 0, m_read, m_program, m_erase };

static void flash_reset(uint32_t sectors, int garbage)
{
    size_t i;
    ring_sectors = sectors;
    for (i = 0; i < sizeof img; i++) img[i] = garbage ? (uint8_t)rand() : 0xFF;
    memset(img, 0xA5, GUARD);                                    /* guards hold a pattern */
    memset(&img[GUARD + sectors * JR_SECTOR], 0xA5, sizeof img - GUARD - sectors * JR_SECTOR);
    violations = 0; programs = 0; memset(erases, 0, sizeof erases);
    cut_after = -1; prog_error = prog_silent = erase_cut = 0;
}
static int guards_intact(void)
{
    size_t i;
    for (i = 0; i < GUARD; i++) if (img[i] != 0xA5) return 0;
    for (i = GUARD + ring_sectors * JR_SECTOR; i < sizeof img; i++) if (img[i] != 0xA5) return 0;
    return 1;
}
static int sector_ff(uint32_t s)
{
    uint32_t i; const uint8_t *p = at(BASE + s * JR_SECTOR);
    for (i = 0; i < JR_SECTOR; i++) if (p[i] != 0xFF) return 0;
    return 1;
}

/* --------------------------------------------------------------------- helpers */
typedef struct { uint32_t n; uint8_t fill[60]; } payload_t;
static payload_t pl(uint32_t n) { payload_t p; unsigned i; p.n = n; for (i = 0; i < sizeof p.fill; i++) p.fill[i] = (uint8_t)(n * 7 + i); return p; }

static uint32_t put(jr_ring_t *r, uint32_t n) { payload_t p = pl(n); return jr_append(r, JR_T_JOB_SUMMARY, 1000u + n / 100u, &p, sizeof p); }

static int readable(jr_ring_t *r, uint32_t seq, uint32_t n)
{
    uint8_t buf[JR_RECORD]; const jr_hdr_t *h = (const jr_hdr_t *)buf; payload_t p, e = pl(n);
    if (jr_read_seq(r, seq, buf)) return 0;
    memcpy(&p, buf + sizeof(jr_hdr_t), sizeof p);
    return h->seq == seq && h->type == JR_T_JOB_SUMMARY && h->len == sizeof p && h->boot_id == 1000u + n / 100u && !memcmp(&p, &e, sizeof p);
}

/* count records readable by seq, newest first; also the oldest readable seq */
static uint32_t retained(jr_ring_t *r, uint32_t *oldest)
{
    uint8_t buf[JR_RECORD]; uint32_t s, n = 0;
    *oldest = 0;
    for (s = r->next_seq - 1; s >= 1; s--) {
        if (jr_read_seq(r, s, buf)) break;
        n++; *oldest = s;
        if (s == 1) break;
    }
    return n;
}

/* ===================================================================== tests */
static void j1_crc(void)
{
    CHECK(jr_crc32c("123456789", 9) == 0xE3069283u, "J1 CRC-32C check value (got %08x)", (unsigned)jr_crc32c("123456789", 9));
}

static void j2_erased(void)
{
    jr_ring_t r;
    flash_reset(8, 0);
    CHECK(jr_mount(&r, &F, BASE, 8) == 0, "J2 mount");
    CHECK(r.next_seq == 1 && r.head == 0 && r.valid_records == 0 && r.crc_errors_at_mount == 0, "J2 empty ring state");
    CHECK(sector_ff(1) && violations == 0, "J2 sector ahead erased, no violation");
}

static void j3_garbage(void)
{
    jr_ring_t r;
    flash_reset(8, 1);
    CHECK(jr_mount(&r, &F, BASE, 8) == 0, "J3 mount over garbage");
    CHECK(r.next_seq == 1 && r.valid_records == 0 && r.crc_errors_at_mount > 0, "J3 garbage counted as CRC errors (%u)", r.crc_errors_at_mount);
    CHECK(sector_ff(0) && sector_ff(1), "J3 head sector and the one ahead erased");
    CHECK(put(&r, 1) == 1 && readable(&r, 1, 1), "J3 append after garbage");
    CHECK(guards_intact() && violations == 0, "J3 nothing outside the ring touched");
}

static void j4_roundtrip(void)
{
    jr_ring_t r; uint8_t buf[JR_RECORD]; uint32_t i, s;
    flash_reset(8, 0); jr_mount(&r, &F, BASE, 8);
    for (i = 1; i <= 50; i++) { s = put(&r, i); CHECK(s == i, "J4 append %u returns seq %u", i, s); }
    for (i = 1; i <= 50; i++) CHECK(readable(&r, i, i), "J4 record %u reads back", i);
    CHECK(jr_read_seq(&r, 0, buf) != 0 && jr_read_seq(&r, 51, buf) != 0 && jr_read_seq(&r, 1000, buf) != 0, "J4 out-of-range seq refused");
    CHECK(r.valid_records == 50 && r.head == 50, "J4 head and count");
}

static void j5_remount(void)
{
    jr_ring_t r; uint32_t i;
    flash_reset(8, 0); jr_mount(&r, &F, BASE, 8);
    for (i = 1; i <= 37; i++) put(&r, i);
    CHECK(jr_mount(&r, &F, BASE, 8) == 0, "J5 remount");
    CHECK(r.next_seq == 38 && r.head == 37 && r.valid_records == 37 && r.oldest_seq == 1 && r.crc_errors_at_mount == 0, "J5 state recovered");
    for (i = 1; i <= 37; i++) CHECK(readable(&r, i, i), "J5 record %u after remount", i);
    CHECK(put(&r, 38) == 38 && readable(&r, 38, 38), "J5 appending continues the sequence");
}

static void j6_long_run(void)
{
    jr_ring_t r; uint32_t i, s, n, oldest, lo = 0xFFFFFFFFu, hi = 0;
    const uint32_t S = 8;
    int ahead_ok = 1, readable_ok = 1;
    flash_reset(S, 0); jr_mount(&r, &F, BASE, S);
    for (i = 1; i <= 2000; i++) {
        s = put(&r, i);
        if (s != i) { CHECK(0, "J6 append %u returned %u", i, s); break; }
        if (!sector_ff((r.head / JR_PER_SECTOR + 1u) % S)) ahead_ok = 0;
        if (i > S * JR_PER_SECTOR && (i % 7) == 0) {
            n = retained(&r, &oldest);
            if (n < lo) lo = n;
            if (n > hi) hi = n;
            if (oldest != r.next_seq - n) readable_ok = 0;
        }
    }
    CHECK(ahead_ok, "J6 the sector after the head sector is erased after every append");
    /* min: the head sector just filled and the one after it erased; max: one slot short of
     * filling the head sector (the full sector triggers the next erase-ahead) */
    CHECK(lo >= (S - 2) * JR_PER_SECTOR && hi <= (S - 1) * JR_PER_SECTOR - 1, "J6 retention %u..%u within %u..%u", lo, hi, (S - 2) * JR_PER_SECTOR, (S - 1) * JR_PER_SECTOR - 1);
    CHECK(lo == (S - 2) * JR_PER_SECTOR && hi == (S - 1) * JR_PER_SECTOR - 1, "J6 retention bounds are reached exactly");
    CHECK(r.valid_records == retained(&r, &oldest) && r.oldest_seq == oldest, "J6 valid_records %u and oldest_seq %u stay exact", r.valid_records, r.oldest_seq);
    CHECK(readable_ok, "J6 retained records are exactly the newest ones, without gaps");
    for (i = 2000 - (S - 2) * JR_PER_SECTOR + 1; i <= 2000; i++) if (!readable(&r, i, i)) { CHECK(0, "J6 newest record %u unreadable", i); break; }
    CHECK(guards_intact() && violations == 0, "J6 no access outside the ring");
}

static void j7_remount_wrapped(void)
{
    jr_ring_t r; uint32_t i, n, oldest, head;
    flash_reset(8, 0); jr_mount(&r, &F, BASE, 8);
    for (i = 1; i <= 1003; i++) put(&r, i);
    head = r.head;
    CHECK(jr_mount(&r, &F, BASE, 8) == 0 && r.next_seq == 1004 && r.head == head, "J7 remount after wrap finds the head (%u vs %u)", r.head, head);
    n = retained(&r, &oldest);
    CHECK(n >= 6 * JR_PER_SECTOR && oldest == 1004 - n && r.oldest_seq == oldest, "J7 retained %u, oldest %u (mount says %u)", n, oldest, r.oldest_seq);
    CHECK(put(&r, 1004) == 1004 && readable(&r, 1004, 1004), "J7 append after remount");
}

static void j8_torn(void)
{
    static const int cuts[] = { 0, 4, 20, 100, 252 };     /* nothing / partial header / header / payload / all but CRC */
    unsigned c;
    for (c = 0; c < sizeof cuts / sizeof cuts[0]; c++) {
        jr_ring_t r; uint32_t i;
        flash_reset(8, 0); jr_mount(&r, &F, BASE, 8);
        for (i = 1; i <= 20; i++) put(&r, i);
        cut_after = cuts[c];
        (void)put(&r, 21);                 /* power is lost during this program ... */
        cut_after = -1;
        CHECK(jr_mount(&r, &F, BASE, 8) == 0, "J8 cut %d: remount", cuts[c]);   /* ... and comes back */
        CHECK(r.next_seq == 21, "J8 cut %d: the torn record does not count (next_seq %u)", cuts[c], r.next_seq);
        CHECK(cuts[c] == 0 || r.crc_errors_at_mount == 1, "J8 cut %d: torn slot reported (%u)", cuts[c], r.crc_errors_at_mount);
        CHECK(put(&r, 21) == 21, "J8 cut %d: the sequence continues without a gap", cuts[c]);
        for (i = 1; i <= 21; i++) if (!readable(&r, i, i)) { CHECK(0, "J8 cut %d: record %u unreadable after the torn slot", cuts[c], i); break; }
    }
}

static void j9_program_failures(void)
{
    jr_ring_t r; uint32_t i, head;
    flash_reset(8, 0); jr_mount(&r, &F, BASE, 8);
    for (i = 1; i <= 10; i++) put(&r, i);
    head = r.head;
    prog_error = 1;
    CHECK(put(&r, 11) == 0, "J9 program error reported");
    prog_error = 0;
    CHECK(r.head == head + 1 && r.next_seq == 11, "J9 slot consumed, sequence not");
    prog_silent = 1;
    CHECK(put(&r, 11) == 0, "J9 a program that writes nothing is caught by the read-back");
    prog_silent = 0;
    cut_after = 120;
    CHECK(put(&r, 11) == 0, "J9 a partial program is caught by the read-back");
    cut_after = -1;
    CHECK(r.head == head + 3 && put(&r, 11) == 11, "J9 the next append uses a fresh slot and seq 11");
    for (i = 1; i <= 11; i++) CHECK(readable(&r, i, i), "J9 record %u readable across three consumed slots", i);
    CHECK(jr_mount(&r, &F, BASE, 8) == 0 && r.next_seq == 12, "J9 remount");
    for (i = 1; i <= 11; i++) CHECK(readable(&r, i, i), "J9 record %u readable after remount", i);
}

static void j10_erase_cut(void)
{
    jr_ring_t r; uint32_t i, ahead;
    flash_reset(4, 0); jr_mount(&r, &F, BASE, 4);
    for (i = 1; i <= 4 * JR_PER_SECTOR; i++) put(&r, i);          /* fill once: sector 1 now holds old data */
    for (i = 4 * JR_PER_SECTOR + 1; i < 5 * JR_PER_SECTOR; i++) put(&r, i);   /* head at the end of sector 0 */
    erase_cut = 1;
    put(&r, 5 * JR_PER_SECTOR);                                    /* enters sector 1, erases sector 2 only halfway */
    erase_cut = 0;
    ahead = (r.head / JR_PER_SECTOR + 1u) % 4;
    CHECK(!sector_ff(ahead), "J10 precondition: sector ahead only half erased");
    CHECK(jr_mount(&r, &F, BASE, 4) == 0 && sector_ff(ahead), "J10 mount completes the interrupted erase");
    CHECK(put(&r, 5 * JR_PER_SECTOR + 1) == 5 * JR_PER_SECTOR + 1, "J10 append after the repair");
}

static void j11_oversize(void)
{
    jr_ring_t r; uint8_t big[JR_RECORD]; uint32_t head;
    flash_reset(8, 0); jr_mount(&r, &F, BASE, 8);
    memset(big, 1, sizeof big); head = r.head;
    CHECK(jr_append(&r, 1, 1, big, JR_RECORD - 23) == 0 && r.head == head && programs == 0, "J11 233-byte payload refused, nothing written");
    CHECK(jr_append(&r, 1, 1, big, JR_RECORD - 24) == 1, "J11 232-byte payload accepted");
}

static void j12_wear(void)
{
    jr_ring_t r; uint32_t i, mn = 0xFFFFFFFFu, mx = 0;
    flash_reset(8, 0); jr_mount(&r, &F, BASE, 8);
    memset(erases, 0, sizeof erases);
    for (i = 1; i <= 8 * JR_PER_SECTOR * 10; i++) put(&r, i);
    for (i = 0; i < 8; i++) { if (erases[i] < mn) mn = erases[i]; if (erases[i] > mx) mx = erases[i]; }
    CHECK(mx - mn <= 1 && mn >= 9, "J12 erases per sector even (%u..%u over 10 wraps)", mn, mx);
}

static void j13_real_rings(void)
{
    static const struct { uint32_t sectors, min_records; const char *what; } c[] = {
        { 72, 1120, "summary ring (LOG-02: >= 1000 job summaries plus BOOT records)" },
        { 24, 352,  "detail ring" },
    };
    unsigned k;
    for (k = 0; k < 2; k++) {
        jr_ring_t r; uint32_t i, n, oldest, lo = 0xFFFFFFFFu, total = c[k].sectors * JR_PER_SECTOR;
        flash_reset(c[k].sectors, 0); jr_mount(&r, &F, BASE, c[k].sectors);
        for (i = 1; i <= 3 * total; i++) {
            put(&r, i);
            if (i > total && (i % JR_PER_SECTOR) == 0) { n = retained(&r, &oldest); if (n < lo) lo = n; }   /* worst point: a sector just filled, the next erased ahead */
        }
        CHECK(lo >= c[k].min_records, "J13 %s keeps at least %u records (min seen %u)", c[k].what, c[k].min_records, lo);
        CHECK(guards_intact() && violations == 0, "J13 %s: no access outside the ring", c[k].what);
    }
}

int main(void)
{
    srand(12345);
    j1_crc(); j2_erased(); j3_garbage(); j4_roundtrip(); j5_remount(); j6_long_run(); j7_remount_wrapped();
    j8_torn(); j9_program_failures(); j10_erase_cut(); j11_oversize(); j12_wear(); j13_real_rings();
    printf("test_journal: %d checks, %d failures -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
