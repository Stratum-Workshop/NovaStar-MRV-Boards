/* MRV308_Rebuild - host unit tests for fw/store.c (manifest / configuration / calibration
 * records, MAC from UID; docs/02 §3, §7).
 * STATUS: written offline 2026-12-04, not compiled, not run. Plain C99:
 *   gcc -std=c99 -Wall -Wextra -O1 -I.. test_store.c ../store.c ../journal.c -o test_store
 * store.c needs hal_uid() and spiflash_read/program/erase4k(); they are provided here, over a
 * RAM model of external Flash 0x300000..0x305FFF with NOR semantics and injectable faults.
 *
 * Golden vectors, computed on 2026-12-04 by re-implementing the Python tools step by step
 * (PowerShell; CRC-32C self-test E3069283 passed):
 *   MAC for this board's UID 32375B0D 01183338 36303736 (SWD_PICO_REPORT_RU.md), computed as
 *   host/rebuild_bridge.py mac_from_uid does it            -> 02:98:a6:2a:45:df
 *   a manifest page packed as host/make_fpga_slot.py pack_manifest does it  -> GOLDEN below
 * so S2/S3 check that the firmware and the host tools agree byte for byte.
 *
 *  S1  record sizes (RAM: used fields only; Flash: 256-byte page, CRC at 252), field offsets
 *  S2  manifest page = make_fpga_slot.py layout
 *  S3  MAC: golden value for this board, locally administered unicast, no collisions in 5000 UIDs
 *  S4  empty Flash: no manifest, no calibration, configuration created once with defaults
 *  S5  ping-pong: saves alternate copies, sequence +1, the other copy left intact
 *  S6  tool-made manifest (both copies equal) -> the firmware's first save goes to copy B
 *  S7  save torn by power loss: old record still loads, the next save reuses the torn copy
 *  S8  erase failure: error, Flash unchanged    S9  corrupted newest copy: falls back
 *  S10 sequence wrap 0xFFFFFFFF -> 0           S11 calibration round trip
 *  S12 nothing written outside 0x300000..0x305FFF
 *  S13 MON-10 Flash status: JEDEC capacity, valid copies per record (kept current by every
 *      write), manifest slots as stored, web image CRC, read-back failures counted */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include "store.h"
#include "spiflash.h"
#include "journal.h"
#include "hal.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* --------------------------------------------------------------------- stubs */
#define LO 0x300000u
#define HI 0x310000u                      /* manifest A/B, config A/B, calibration A/B, web image (40 KiB) */
static uint8_t  fl[HI - LO];
static unsigned violations, erases, programs;
static int      cut_after = -1, prog_error, erase_error;
static uint32_t uid_now[3] = { 0x32375B0Du, 0x01183338u, 0x36303736u };

void hal_uid(uint32_t uid[3]) { memcpy(uid, uid_now, sizeof uid_now); }
void hal_wdt_kick(void) { }
uint32_t spiflash_err[SF_ERR_N];
static uint32_t jedec_now = 0xC84016u;
uint32_t spiflash_jedec(void) { return jedec_now; }
static uint8_t slot_hdr[256];             /* read-only page at 0x310000: slot 0's "MRS1" header (S14) */
int spiflash_read(uint32_t a, void *d, size_t n)
{
    if (a >= 0x310000u && a + n <= 0x310100u) { memcpy(d, &slot_hdr[a - 0x310000u], n); return 0; }
    if (a < LO || a + n > HI) { memset(d, 0xFF, n); return -1; }
    memcpy(d, &fl[a - LO], n);
    return 0;
}
int spiflash_program(uint32_t a, const void *s, size_t n)
{
    const uint8_t *p = (const uint8_t *)s; size_t i, k = n;
    if (a < LO || a + n > HI || n > 256 || (a % 256) + n > 256) { violations++; return -1; }
    programs++;
    if (prog_error) return -1;
    if (cut_after >= 0 && (size_t)cut_after < n) k = (size_t)cut_after;
    for (i = 0; i < k; i++) fl[a - LO + i] &= p[i];       /* NOR: bits only go 1 -> 0 */
    return 0;
}
int spiflash_erase4k(uint32_t a)
{
    if (a < LO || a + 4096 > HI || (a % 4096)) { violations++; return -1; }
    erases++;
    if (erase_error) return -1;
    memset(&fl[a - LO], 0xFF, 4096);
    return 0;
}

static void flash_blank(void) { memset(fl, 0xFF, sizeof fl); violations = erases = programs = 0; cut_after = -1; prog_error = erase_error = 0; }
static uint8_t *page(uint32_t a) { return &fl[a - LO]; }
static uint32_t u32at(uint32_t a, unsigned off) { uint32_t v; memcpy(&v, page(a) + off, 4); return v; }
static int page_valid(uint32_t a, uint32_t magic)
{
    uint32_t crc = u32at(a, 252);
    return u32at(a, 0) == magic && crc == jr_crc32c(page(a), 252);
}
/* a valid record of any type: magic, seq, payload byte fill, CRC */
static void make_rec(uint32_t a, uint32_t magic, uint32_t seq, uint8_t fill)
{
    uint32_t crc;
    memset(page(a), fill, 256);
    memcpy(page(a), &magic, 4); memcpy(page(a) + 4, &seq, 4);
    crc = jr_crc32c(page(a), 252); memcpy(page(a) + 252, &crc, 4);
}

/* --------------------------------------------------------------------- golden data */
static const char GOLDEN_MANIFEST_HEX[] =
    "4d524231010000000100000000013100bbc70200785634120001020304050607"
    "08090a0b0c0d0e0f101112131415161718191a1b1c1d1e1fa4192c6d09011900"
    "0200000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "00000000000000000000000000000000000000000000000000000000e61dd880";
static const uint8_t GOLDEN_MAC[6] = { 0x02, 0x98, 0xa6, 0x2a, 0x45, 0xdf };

static void hex2bin(const char *h, uint8_t *b, size_t n)
{
    size_t i; unsigned v;
    for (i = 0; i < n; i++) { sscanf(h + 2 * i, "%2x", &v); b[i] = (uint8_t)v; }
}
/* the same content, built field by field; *page = its 256-byte Flash form */
static void golden_manifest(manifest_t *m, uint8_t page_out[256])
{
    unsigned i; uint32_t crc;
    memset(m, 0, sizeof *m);
    m->magic = MANIFEST_MAGIC; m->sequence = 1; m->layout_version = 1;
    m->slot[0].offset = 0x310100u; m->slot[0].length = 182203u; m->slot[0].crc32c = 0x12345678u;
    for (i = 0; i < 32; i++) m->slot[0].sha256[i] = (uint8_t)i;
    m->slot[0].build_id = 0x6D2C19A4u; m->slot[0].phy_tx_delay = 0x0109; m->slot[0].phy_rx_delay = 0x0019;
    m->slot[0].state = SLOT_TRIAL; m->slot[0].boot_attempts = 0;
    m->active = 0;
    memset(page_out, 0, 256); memcpy(page_out, m, sizeof *m);
    crc = jr_crc32c(page_out, 252); memcpy(page_out + 252, &crc, 4);
}

/* ===================================================================== tests */
static void s1_layout(void)
{
    CHECK(sizeof(manifest_t) == 125 && sizeof(config_t) == 36 && sizeof(cal_t) == 96, "S1 RAM records hold only the used fields (125/36/96)");
    CHECK(STORE_REC_LEN == 256 && STORE_CRC_OFF == 252, "S1 Flash page 256 bytes, CRC at offset 252");
    CHECK(sizeof(manifest_slot_t) == 56 && offsetof(manifest_t, slot) == 12 && offsetof(manifest_t, active) == 124, "S1 manifest slot table at 12, active at 124");
    CHECK(offsetof(manifest_slot_t, build_id) == 44 && offsetof(manifest_slot_t, state) == 52, "S1 slot field offsets");
    CHECK(offsetof(cal_t, pts) == 24 && offsetof(cal_t, note) == 72, "S1 calibration field offsets (docs: store.h comments)");
    CHECK(jr_crc32c("123456789", 9) == 0xE3069283u, "S1 CRC-32C check value");
}

static void s2_manifest_golden(void)
{
    uint8_t g[256], p[256]; manifest_t m, l; uint32_t crc;
    hex2bin(GOLDEN_MANIFEST_HEX, g, 256);
    golden_manifest(&m, p);
    memcpy(&crc, p + 252, 4);
    CHECK(memcmp(p, g, 256) == 0, "S2 manifest page bytes equal host/make_fpga_slot.py's packing");
    CHECK(crc == 0x80D81DE6u, "S2 manifest CRC-32C (got %08x)", (unsigned)crc);
    flash_blank();
    memcpy(page(PART_MANIFEST_A), g, 256); memcpy(page(PART_MANIFEST_B), g, 256);
    CHECK(manifest_load(&l) == 0 && memcmp(&l, g, sizeof l) == 0, "S2 a tool-made manifest loads unchanged");
    CHECK(l.slot[0].offset == 0x310100u && l.slot[0].length == 182203u && l.slot[0].build_id == 0x6D2C19A4u &&
          l.slot[0].phy_tx_delay == 0x0109 && l.slot[0].phy_rx_delay == 0x0019 && l.slot[0].state == SLOT_TRIAL &&
          l.slot[1].state == SLOT_EMPTY && l.active == 0, "S2 decoded fields");
}

static void s3_mac(void)
{
    uint8_t mac[6], seen[5000][5]; unsigned i, j, dup = 0, bad = 0;
    mac_from_uid(mac);
    CHECK(memcmp(mac, GOLDEN_MAC, 6) == 0, "S3 MAC for this board = 02:98:a6:2a:45:df (got %02x:%02x:%02x:%02x:%02x:%02x)",
          mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    srand(7);
    for (i = 0; i < 5000; i++) {
        uid_now[0] = (uint32_t)rand() << 16 ^ (uint32_t)rand(); uid_now[1] = (uint32_t)rand() << 16 ^ (uint32_t)rand(); uid_now[2] = i;
        mac_from_uid(mac);
        if (mac[0] != 0x02) bad++;
        memcpy(seen[i], mac + 1, 5);
        for (j = 0; j < i; j++) if (!memcmp(seen[j], seen[i], 5)) { dup++; break; }
    }
    CHECK(bad == 0, "S3 every MAC is locally administered unicast (first byte 02)");
    CHECK(dup == 0, "S3 no collision among 5000 UIDs (%u)", dup);
    uid_now[0] = 0x32375B0Du; uid_now[1] = 0x01183338u; uid_now[2] = 0x36303736u;
}

static void s4_empty(void)
{
    manifest_t m; config_t c, c2; cal_t k; unsigned i, nz = 0;
    flash_blank();
    CHECK(manifest_load(&m) == -1, "S4 no manifest on blank Flash");
    CHECK(cal_load(&k) == -1, "S4 no calibration on blank Flash");
    for (i = 0; i < sizeof k; i++) nz |= ((uint8_t *)&k)[i];
    CHECK(nz == 0, "S4 calibration zeroed: every quantity uncalibrated");
    CHECK(config_load(&c) == 1, "S4 first boot creates the configuration");
    CHECK(memcmp(c.mac, GOLDEN_MAC, 6) == 0 && c.static_mask == 0xFFFFFF00u && c.tz_offset_min == 180 && c.http_port == 80 &&
          c.static_ip == 0 && c.ntp_server == 0 && c.net_flags == 0, "S4 defaults: UID MAC, /24, Moscow, port 80, no static, NTP from DHCP");
    CHECK(page_valid(PART_CONFIG_A, CONFIG_MAGIC) && u32at(PART_CONFIG_A, 4) == 1 && !page_valid(PART_CONFIG_B, CONFIG_MAGIC), "S4 written to copy A, sequence 1");
    uid_now[0] ^= 1;                                       /* even if the UID read changed, */
    CHECK(config_load(&c2) == 0 && memcmp(c2.mac, GOLDEN_MAC, 6) == 0, "S4 the stored MAC is used from then on");
    uid_now[0] ^= 1;
}

static void s5_pingpong(void)
{
    config_t c; unsigned i;
    flash_blank();
    config_load(&c);                                       /* A, seq 1 */
    for (i = 2; i <= 6; i++) {
        uint32_t target = (i % 2 == 0) ? PART_CONFIG_B : PART_CONFIG_A, other = (target == PART_CONFIG_A) ? PART_CONFIG_B : PART_CONFIG_A;
        uint32_t other_seq = u32at(other, 4);
        c.http_port = (uint16_t)(8000 + i);
        CHECK(config_save(&c) == 0, "S5 save %u", i);
        CHECK(u32at(target, 4) == i && page_valid(target, CONFIG_MAGIC), "S5 save %u went to copy %c with sequence %u", i, target == PART_CONFIG_A ? 'A' : 'B', i);
        CHECK(page_valid(other, CONFIG_MAGIC) && u32at(other, 4) == other_seq, "S5 save %u left the other copy intact", i);
        CHECK(config_load(&c) == 0 && c.http_port == 8000 + i && c.sequence == i, "S5 load after save %u returns it", i);
    }
}

static void s6_tool_manifest_then_firmware_save(void)
{
    uint8_t g[256]; manifest_t m;
    hex2bin(GOLDEN_MANIFEST_HEX, g, 256);
    flash_blank();
    memcpy(page(PART_MANIFEST_A), g, 256); memcpy(page(PART_MANIFEST_B), g, 256);
    CHECK(manifest_load(&m) == 0, "S6 load");
    m.slot[0].boot_attempts++;                             /* fw/main.c boot_fpga on a trial slot */
    CHECK(manifest_save(&m) == 0, "S6 save");
    CHECK(memcmp(page(PART_MANIFEST_A), g, 256) == 0, "S6 equal sequences: copy A counts as newest, so copy B is overwritten");
    CHECK(page_valid(PART_MANIFEST_B, MANIFEST_MAGIC) && u32at(PART_MANIFEST_B, 4) == 2, "S6 copy B now sequence 2");
    CHECK(manifest_load(&m) == 0 && m.sequence == 2 && m.slot[0].boot_attempts == 1, "S6 the incremented attempt count is what loads next");
}

static void s7_torn_save(void)
{
    config_t c; unsigned cut;
    static const int cuts[] = { 0, 8, 100, 251 };
    for (cut = 0; cut < 4; cut++) {
        uint32_t seqB;
        flash_blank();
        config_load(&c);                                   /* A seq 1, port 80 */
        c.http_port = 81; config_save(&c);                 /* B seq 2, port 81 */
        seqB = u32at(PART_CONFIG_B, 4);
        c.http_port = 82; cut_after = cuts[cut];
        CHECK(config_save(&c) != 0, "S7 cut %d: a torn save is reported", cuts[cut]);   /* target A */
        cut_after = -1;
        CHECK(config_load(&c) == 0 && c.http_port == 81 && c.sequence == seqB, "S7 cut %d: the previous record still loads", cuts[cut]);
        c.http_port = 83;
        CHECK(config_save(&c) == 0 && u32at(PART_CONFIG_A, 4) == seqB + 1, "S7 cut %d: the next save rewrites the torn copy with sequence %u", cuts[cut], seqB + 1);
        CHECK(config_load(&c) == 0 && c.http_port == 83, "S7 cut %d: and loads", cuts[cut]);
    }
}

static void s8_erase_failure(void)
{
    config_t c; uint8_t before[sizeof fl];
    flash_blank();
    config_load(&c);
    memcpy(before, fl, sizeof fl);
    erase_error = 1; c.http_port = 99;
    CHECK(config_save(&c) == -1, "S8 erase failure reported");
    erase_error = 0;
    CHECK(memcmp(before, fl, sizeof fl) == 0, "S8 Flash unchanged");
    prog_error = 1;
    CHECK(config_save(&c) == -2, "S8 program failure reported");
    prog_error = 0;
    CHECK(config_load(&c) == 0 && c.http_port == 80, "S8 the original record still loads");
}

static void s9_corrupt_newest(void)
{
    config_t c;
    flash_blank();
    config_load(&c);                                       /* A seq 1 */
    c.http_port = 81; config_save(&c);                     /* B seq 2 */
    page(PART_CONFIG_B)[40] ^= 0x01;                       /* one flipped bit */
    CHECK(config_load(&c) == 0 && c.http_port == 80 && c.sequence == 1, "S9 falls back to the older valid copy");
    page(PART_CONFIG_A)[3] = 0;                            /* both broken now */
    CHECK(config_load(&c) == 1 && memcmp(c.mac, GOLDEN_MAC, 6) == 0, "S9 both copies invalid: defaults are recreated, MAC again from the UID");
}

static void s10_wrap(void)
{
    config_t c;
    flash_blank();
    make_rec(PART_CONFIG_A, CONFIG_MAGIC, 0xFFFFFFFFu, 0x11);
    make_rec(PART_CONFIG_B, CONFIG_MAGIC, 0x00000000u, 0x22);
    CHECK(config_load(&c) == 0 && c.sequence == 0 && c.mac[0] == 0x22, "S10 sequence 0 after 0xFFFFFFFF counts as newer");
    CHECK(config_save(&c) == 0 && u32at(PART_CONFIG_A, 4) == 1, "S10 the next save goes to the older copy with sequence 1");
    {
        unsigned i, nz = 0;
        for (i = sizeof(config_t); i < 252; i++) nz |= page(PART_CONFIG_A)[i];
        CHECK(nz == 0 && page_valid(PART_CONFIG_A, CONFIG_MAGIC), "S10 the page beyond the used fields is written as zeros");
    }
}

static void s11_cal_roundtrip(void)
{
    cal_t k, l;
    flash_blank();
    memset(&k, 0, sizeof k);
    k.version = 3; k.flags = CAL_F_VDDA | CAL_F_PA2 | CAL_F_TMCU; k.npts = 3;
    k.pa2_k_q16 = 386547056u; k.pa2_off_mv = -42; k.pa2_resid_mv = 6; k.vrefint_mv = 1207; k.tmcu_offset_cdeg = -318;
    k.pts[0].x_q16 = 81920; k.pts[0].meter_mv = 4512; k.pts[2].spread_lsb = 9;
    k.saved_utc_us = 1796300000123456LL; k.saved_boot = 41; k.vdda_meter_mv = 3301; k.tmcu_ref_cdeg = 2350;
    strcpy(k.note, "UT61E SN1234");
    CHECK(cal_save(&k) == 0, "S11 save");
    CHECK(cal_load(&l) == 0 && memcmp(&k, &l, sizeof k) == 0, "S11 every calibration field survives the round trip");
    CHECK(l.saved_utc_us == 1796300000123456LL && l.pa2_off_mv == -42 && !strcmp(l.note, "UT61E SN1234"), "S11 signed and 64-bit fields intact");
}

static void s12_bounds(void)
{
    CHECK(violations == 0, "S12 no program or erase outside 0x300000..0x305FFF (%u)", violations);
}

static void put_web(uint32_t len, int good_crc)
{
    uint32_t i, hdr[3];
    uint8_t *b = page(PART_WEB) + 12;
    for (i = 0; i < len && i < WEB_MAX; i++) b[i] = (uint8_t)(i * 7u + 3u);
    hdr[0] = WEB_MAGIC; hdr[1] = len; hdr[2] = jr_crc32c(b, len <= WEB_MAX ? len : 0) ^ (good_crc ? 0u : 1u);
    memcpy(page(PART_WEB), hdr, sizeof hdr);
}
static void s13_flash_status(void)
{
    uint8_t g[256]; manifest_t m; config_t c; cal_t k;
    CHECK(flash_bytes_from_jedec(0xC84016u) == 4194304u && flash_bytes_from_jedec(0xEF4018u) == 16777216u, "S13 capacity from JEDEC (GD25Q32 4 MiB, 25Q128 16 MiB)");
    CHECK(flash_bytes_from_jedec(0) == 0 && flash_bytes_from_jedec(0xFFFFFFu) == 0 && flash_bytes_from_jedec(0xC84001u) == 0, "S13 no capacity from a dead bus or nonsense code");
    flash_blank(); memset(&flash_stat, 0x5A, sizeof flash_stat);
    store_scan();
    CHECK(flash_stat.jedec == 0xC84016u && flash_stat.rec[0] == 0 && flash_stat.rec[1] == 0 && flash_stat.rec[2] == 0
          && !flash_stat.have_manifest && flash_stat.web == WEB_NONE && flash_stat.web_len == 0, "S13 blank Flash: no copies, no manifest, no web image");
    config_load(&c);
    CHECK(flash_stat.rec[1] == 1, "S13 first config write: copy A valid, seen without a rescan");
    c.http_port = 81; config_save(&c);
    CHECK(flash_stat.rec[1] == 3, "S13 second write: both copies valid");
    hex2bin(GOLDEN_MANIFEST_HEX, g, 256);
    memcpy(page(PART_MANIFEST_A), g, 256); memcpy(page(PART_MANIFEST_B), g, 256);
    put_web(1000, 1);
    store_scan();
    CHECK(flash_stat.rec[0] == 3 && flash_stat.have_manifest && flash_stat.active == 0 && flash_stat.slot_state[0] == SLOT_TRIAL
          && flash_stat.slot_len[0] == 182203u && flash_stat.slot_state[1] == SLOT_EMPTY && flash_stat.slot_len[1] == 0, "S13 manifest slots as stored");
    CHECK(flash_stat.web == WEB_OK && flash_stat.web_len == 1000, "S13 web image header and CRC verified");
    manifest_load(&m); m.slot[0].state = SLOT_CONFIRMED; manifest_save(&m);
    CHECK(flash_stat.slot_state[0] == SLOT_CONFIRMED, "S13 a manifest save updates the slot state");
    erase_error = 1; m.slot[0].state = SLOT_FAILED; manifest_save(&m); erase_error = 0;
    CHECK(flash_stat.slot_state[0] == SLOT_CONFIRMED && flash_stat.rec[0] == 3, "S13 a failed manifest save reports what the Flash holds, not the RAM copy");
    put_web(1000, 0); store_scan();
    CHECK(flash_stat.web == WEB_BAD_CRC && flash_stat.web_len == 1000, "S13 corrupted web image: CRC mismatch reported");
    put_web(WEB_MAX + 1, 1); store_scan();
    CHECK(flash_stat.web == WEB_NONE, "S13 oversize web header: no image");
    page(PART_CONFIG_B)[40] ^= 1; store_scan();
    CHECK(flash_stat.rec[1] == 1, "S13 corrupted copy B found by the boot scan");
    spiflash_err[SF_ERR_VERIFY] = 0;
    memset(&k, 0, sizeof k); k.version = 1; cut_after = 100;
    CHECK(cal_save(&k) == -3 && spiflash_err[SF_ERR_VERIFY] == 1 && flash_stat.rec[2] == 0, "S13 torn save: read-back failure counted, copy not valid");
    cut_after = -1;
    CHECK(cal_save(&k) == 0 && flash_stat.rec[2] == 1, "S13 the next save rewrites the torn copy A and is valid");
    jedec_now = 0; store_scan(); jedec_now = 0xC84016u;
    CHECK(flash_stat.jedec == 0, "S13 dead SPI bus: JEDEC 0 reported as read");
}

/* S14 (audit 07 findings 3 and 5): the slot header host/make_fpga_slot.py writes, read by
 * slot_info_read(). Golden = make_fpga_slot.py --diagnostic output for the factory .bit
 * (182203 B, CRC-32C 0xD700CA4B) with a record of LE 11828, EBR 45, PLL 2, worst setup -2198 ps,
 * hold -619 ps, timing not accepted (2026-12-05). */
static const char GOLDEN_SLOT_HDR_HEX[] =
    "4d52533101000002bbc702004bca00d711927469f80c02c7d6095bdeea2edf29"
    "968bc6fe2afa108ff26ed3b201abc71c0811146b090111005278363030420000"
    "0000000000000000000000000000000032303236313230355f31323030303000"
    "0000000000000000342e2d0200006af7ffff95fdffff00000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000001c64d597";
static void s14_slot_header(void)
{
    manifest_slot_t s; slot_info_t o; uint32_t crc;
    memset(&s, 0, sizeof s);
    s.offset = 0x310100u; s.length = 182203u; s.crc32c = 0xD700CA4Bu;
    hex2bin(GOLDEN_SLOT_HDR_HEX, slot_hdr, 256);
    CHECK(slot_info_read(&s, &o) == 0 && o.valid && o.kind == SLOT_KIND_DIAG && o.le == 11828 && o.ebr == 45 && o.pll == 2
          && o.timing == 0 && sizeof o == 8,
          "S14 golden make_fpga_slot.py header: diagnostic, LE 11828, EBR 45, PLL 2, not accepted (8 B in SRAM)");
    s.length = 182204u;
    CHECK(slot_info_read(&s, &o) == -2 && !o.valid, "S14 header of another .bit (length differs from the manifest) refused");
    s.length = 182203u; s.crc32c ^= 1;
    CHECK(slot_info_read(&s, &o) == -2 && !o.valid, "S14 bit CRC differs from the manifest: refused");
    s.crc32c ^= 1; slot_hdr[106] ^= 1;
    CHECK(slot_info_read(&s, &o) == -1 && !o.valid, "S14 corrupted header (CRC-32C) refused");
    memset(slot_hdr + 104, 0, 14); crc = jr_crc32c(slot_hdr, 252); memcpy(slot_hdr + 252, &crc, 4);
    CHECK(slot_info_read(&s, &o) == 0 && o.valid && o.le == 0 && o.ebr == 0 && o.timing == 0,
          "S14 header from before 2026-12-05: valid, no figures (telemetry null)");
    s.offset = 0x100u;
    CHECK(slot_info_read(&s, &o) == -1 && !o.valid, "S14 slot offset without room for a header refused");
}

int main(void)
{
    s1_layout(); s2_manifest_golden(); s3_mac(); s4_empty(); s5_pingpong(); s6_tool_manifest_then_firmware_save();
    s7_torn_save(); s8_erase_failure(); s9_corrupt_newest(); s10_wrap(); s11_cal_roundtrip(); s12_bounds(); s13_flash_status();
    s14_slot_header();
    printf("test_store: %d checks, %d failures -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
