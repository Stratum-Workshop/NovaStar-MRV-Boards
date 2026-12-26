/* MRV308_Rebuild - manifest / configuration / calibration records (store.h for the layout).
 * Each record type has two 4 KiB copies; the valid copy with the highest sequence wins and
 * a write always goes to the other copy, so a torn write never destroys the last good one.
 *
 * SRAM (2026-12-04 audit): copies are checked by streaming their CRC in 32-byte reads, so
 * one page buffer (store_page) is enough; it was two (store_page + s2). The RAM structs no
 * longer carry the page padding: writes build the 256-byte page in store_page. */
#include "store.h"
#include "spiflash.h"
#include "journal.h"
#include "hal.h"
#include <stddef.h>
#include <string.h>

typedef char size_check_manifest[(sizeof(manifest_t) == 125 && offsetof(manifest_t, active) == 124) ? 1 : -1];
typedef char size_check_config[(sizeof(config_t) == 36) ? 1 : -1];
typedef char size_check_cal[(sizeof(cal_t) == 96) ? 1 : -1];

#define PIECE 32u

uint8_t store_page[256];

/* the copy at addr has the magic and a matching CRC; *seq = its sequence */
static int copy_valid(uint32_t addr, uint32_t magic, uint32_t *seq)
{
    uint8_t b[PIECE];
    uint32_t off, n, m, c = 0xFFFFFFFFu, crc;
    for (off = 0; off < STORE_CRC_OFF; off += n) {
        n = (STORE_CRC_OFF - off < PIECE) ? STORE_CRC_OFF - off : PIECE;
        if (spiflash_read(addr + off, b, n)) return 0;
        if (off == 0) { memcpy(&m, b, 4); memcpy(seq, b + 4, 4); if (m != magic) return 0; }
        c = jr_crc32c_update(c, b, n);
    }
    if (spiflash_read(addr + STORE_CRC_OFF, b, 4)) return 0;
    memcpy(&crc, b, 4);
    return crc == ~c;
}

/* address of the newer valid copy (0 = none) and its sequence */
static uint32_t pick(uint32_t a, uint32_t b, uint32_t magic, uint32_t *seq)
{
    uint32_t sa = 0, sb = 0;
    int va = copy_valid(a, magic, &sa), vb = copy_valid(b, magic, &sb);
    if (va && (!vb || (int32_t)(sa - sb) >= 0)) { *seq = sa; return a; }
    if (vb) { *seq = sb; return b; }
    return 0;
}

slot_info_t slot_info;

/* the "MRS1" header in front of a manifest slot's .bit (store.h) */
int slot_info_read(const manifest_slot_t *s, slot_info_t *o)
{
    uint8_t b[9];
    uint32_t h, seq, v;
    memset(o, 0, sizeof *o);
    if (s->offset < SLOT_HDR_LEN) return -1;
    h = s->offset - SLOT_HDR_LEN;
    if (!copy_valid(h, SLOT_MAGIC, &seq)) return -1;
    if (spiflash_read(h + 7u, b, 9)) return -1;
    memcpy(&v, b + 1, 4); if (v != s->length) return -2;
    memcpy(&v, b + 5, 4); if (v != s->crc32c) return -2;
    o->kind = b[0];
    if (spiflash_read(h + 104u, b, 5)) return -1;
    memcpy(&o->le, b, 2); o->ebr = b[2]; o->pll = b[3]; o->timing = b[4];
    o->valid = 1;
    return 0;
}

static int load_rec(void *rec, size_t used, uint32_t a, uint32_t b, uint32_t magic)
{
    uint32_t seq, at = pick(a, b, magic, &seq);
    if (!at || spiflash_read(at, rec, used)) return -1;
    return 0;
}

static void rescan_rec(uint32_t magic);
static int write_rec_(void *rec, size_t used, uint32_t a, uint32_t b, uint32_t magic);
static int write_rec(void *rec, size_t used, uint32_t a, uint32_t b, uint32_t magic)
{
    int r = write_rec_(rec, used, a, b, magic);
    if (r == -3) spiflash_err[SF_ERR_VERIFY]++;
    rescan_rec(magic);                                  /* MON-10: copies as they are now */
    return r;
}
static int write_rec_(void *rec, size_t used, uint32_t a, uint32_t b, uint32_t magic)
{
    uint8_t chk[PIECE];
    uint32_t seq = 0, crc, off, cur = pick(a, b, magic, &seq);
    uint32_t target = (cur == a) ? b : a;                /* overwrite the older / invalid copy */
    seq++;
    memcpy(rec, &magic, 4); memcpy((uint8_t *)rec + 4, &seq, 4);
    memset(store_page, 0, sizeof store_page);
    memcpy(store_page, rec, used);
    crc = jr_crc32c(store_page, STORE_CRC_OFF); memcpy(store_page + STORE_CRC_OFF, &crc, 4);
    if (spiflash_erase4k(target)) return -1;
    if (spiflash_program(target, store_page, STORE_REC_LEN)) return -2;
    for (off = 0; off < STORE_REC_LEN; off += PIECE)
        if (spiflash_read(target + off, chk, PIECE) || memcmp(chk, store_page + off, PIECE)) return -3;
    return 0;
}

/* ---- MON-10 Flash status */
flash_stat_t flash_stat;

static uint8_t copies(uint32_t a, uint32_t b, uint32_t magic)
{
    uint32_t s;
    return (uint8_t)((copy_valid(a, magic, &s) ? 1u : 0u) | (copy_valid(b, magic, &s) ? 2u : 0u));
}
static void rescan_rec(uint32_t magic)
{
    if (magic == MANIFEST_MAGIC) flash_stat.rec[0] = copies(PART_MANIFEST_A, PART_MANIFEST_B, magic);
    else if (magic == CONFIG_MAGIC) flash_stat.rec[1] = copies(PART_CONFIG_A, PART_CONFIG_B, magic);
    else if (magic == CAL_MAGIC) flash_stat.rec[2] = copies(PART_CAL_A, PART_CAL_B, magic);
}
static void note_manifest(const manifest_t *m)
{
    unsigned i;
    flash_stat.have_manifest = 1; flash_stat.active = (uint8_t)(m->active & 1u);
    for (i = 0; i < 2; i++) { flash_stat.slot_state[i] = m->slot[i].state; flash_stat.slot_len[i] = m->slot[i].length; }
}

uint32_t flash_bytes_from_jedec(uint32_t jedec)
{
    unsigned c = jedec & 0xFFu;                        /* SPI NOR capacity code: 2^c bytes */
    if (jedec == 0 || jedec == 0xFFFFFFu || c < 0x14u || c > 0x1Bu) return 0;
    return 1u << c;
}

void store_scan(void)
{
    uint32_t hdr[3], off, n, c = 0xFFFFFFFFu;
    uint8_t b[PIECE];
    manifest_t m;
    flash_stat.jedec = spiflash_jedec();
    rescan_rec(MANIFEST_MAGIC); rescan_rec(CONFIG_MAGIC); rescan_rec(CAL_MAGIC);
    flash_stat.have_manifest = 0;
    if (manifest_load(&m) == 0) note_manifest(&m);
    flash_stat.web = WEB_NONE; flash_stat.web_len = 0;
    if (spiflash_read(PART_WEB, hdr, sizeof hdr) || hdr[0] != WEB_MAGIC || hdr[1] == 0 || hdr[1] > WEB_MAX) return;
    for (off = 0; off < hdr[1]; off += n) {
        n = hdr[1] - off < PIECE ? hdr[1] - off : PIECE;
        if (spiflash_read(PART_WEB + 12u + off, b, n)) return;
        c = jr_crc32c_update(c, b, n);
        if ((off & 0xFFFu) == 0) hal_wdt_kick();
    }
    flash_stat.web_len = hdr[1];
    flash_stat.web = (~c == hdr[2]) ? WEB_OK : WEB_BAD_CRC;
}

int manifest_load(manifest_t *m) { return load_rec(m, sizeof *m, PART_MANIFEST_A, PART_MANIFEST_B, MANIFEST_MAGIC); }
int manifest_save(manifest_t *m)
{
    int r = write_rec(m, sizeof *m, PART_MANIFEST_A, PART_MANIFEST_B, MANIFEST_MAGIC);
    manifest_t cur;
    flash_stat.have_manifest = 0;
    if (manifest_load(&cur) == 0) note_manifest(&cur);   /* what the Flash now holds, not what RAM wanted */
    return r;
}

void mac_from_uid(uint8_t mac[6])
{
    /* NET-02: stable per board, locally administered, unicast. 40 bits of CRC-32C mixing of
     * the 96-bit UID (unique per GD32) - not an IEEE allocation; an explicit MAC can be
     * stored in the configuration instead. */
    uint32_t uid[3], h1, h2;
    uint8_t buf[18];
    hal_uid(uid);
    memcpy(buf, uid, 12); memcpy(buf + 12, "MRV308", 6);
    h1 = jr_crc32c(buf, 18);
    buf[0] ^= 0x5A;
    h2 = jr_crc32c(buf, 18);
    mac[0] = 0x02;                                      /* locally administered, unicast */
    mac[1] = (uint8_t)(h1 >> 24); mac[2] = (uint8_t)(h1 >> 16); mac[3] = (uint8_t)(h1 >> 8);
    mac[4] = (uint8_t)h1;         mac[5] = (uint8_t)(h2 >> 24);
}

int config_load(config_t *c)
{
    if (load_rec(c, sizeof *c, PART_CONFIG_A, PART_CONFIG_B, CONFIG_MAGIC) == 0) return 0;
    /* first boot: defaults, MAC from UID, written once so the MAC never changes again */
    memset(c, 0, sizeof *c);
    mac_from_uid(c->mac);
    c->static_mask = 0xFFFFFF00u;
    c->tz_offset_min = 180;                             /* Europe/Moscow, UTC+3 (TIME-02) */
    c->http_port = 80;
    return config_save(c) == 0 ? 1 : -1;                /* 1 = created */
}
int config_save(config_t *c) { return write_rec(c, sizeof *c, PART_CONFIG_A, PART_CONFIG_B, CONFIG_MAGIC); }

int cal_save(cal_t *c) { return write_rec(c, sizeof *c, PART_CAL_A, PART_CAL_B, CAL_MAGIC); }

int cal_load(cal_t *c)
{
    if (load_rec(c, sizeof *c, PART_CAL_A, PART_CAL_B, CAL_MAGIC) == 0) return 0;
    memset(c, 0, sizeof *c);
    return -1;
}
