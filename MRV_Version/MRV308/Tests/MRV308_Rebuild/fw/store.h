/* MRV308_Rebuild - manifest, configuration and calibration records in external Flash
 * (docs/02 §2-§3, §7).
 *
 * Flash form of every record: one 256-byte page = the C struct below, then zero bytes up to
 * offset 251, then CRC-32C of bytes 0..251 at offset 252 (little-endian). The structs hold
 * only the used fields, so the RAM copies do not carry the padding (2026-12-04 audit: the
 * GD32 static SRAM left 676 B of stack against 1536 B). store.c pads on write and reads only
 * the used bytes; reserved bytes are written as zero. host/make_fpga_slot.py packs the
 * manifest page with the same layout (test_store.c S2 golden page). */
#ifndef STORE_H
#define STORE_H
#include <stdint.h>

#define MANIFEST_MAGIC 0x3142524Du   /* "MRB1" little-endian */
#define CONFIG_MAGIC   0x3143524Du   /* "MRC1" */
#define CAL_MAGIC      0x314B524Du   /* "MRK1" */

enum { SLOT_EMPTY = 0, SLOT_WRITTEN = 1, SLOT_TRIAL = 2, SLOT_CONFIRMED = 3, SLOT_FAILED = 4 };

#pragma pack(push, 1)
typedef struct {
    uint32_t offset, length, crc32c;
    uint8_t  sha256[32];
    uint32_t build_id;
    uint16_t phy_tx_delay, phy_rx_delay;   /* D08:11 / D08:15 values validated for this build */
    uint8_t  state, boot_attempts, reserved[2];
} manifest_slot_t;                         /* 56 bytes */
typedef struct {
    uint32_t magic, sequence, layout_version;
    manifest_slot_t slot[2];
    uint8_t  active;
} manifest_t;                              /* 125 bytes; on Flash zeros to 251, CRC at 252 */

typedef struct {
    uint32_t magic, sequence;
    uint8_t  mac[6];
    uint8_t  net_flags;                    /* NET_STATIC_FB / NET_STATIC_ONLY */
    uint8_t  reserved0;
    uint32_t static_ip, static_mask, static_gw;
    uint32_t ntp_server;                   /* 0 = use DHCP option 42 */
    int16_t  tz_offset_min;                /* display only; journal is UTC (TIME-02) */
    uint16_t http_port;
} config_t;                                /* 36 bytes; on Flash zeros to 251, CRC at 252 */

/* Calibration (MON-06/07/09), written only by the service-console "cal save" command
 * (fw/calib.c). Each quantity is valid only if its flag is set; otherwise telemetry stays
 * "est" / "uncal" / "na". */
#define CAL_F_VDDA 0x01u                   /* vrefint_mv from a meter reading of VDDA */
#define CAL_F_PA2  0x02u                   /* board input voltage fit from PA2 */
#define CAL_F_TMCU 0x04u                   /* GD32 temperature sensor offset */
typedef struct {
    uint32_t magic, sequence;
    uint16_t version;                      /* +1 at every "cal save"; reported in /api/id */
    uint8_t  flags;                        /* CAL_F_* */
    uint8_t  npts;                         /* PA2 meter points in pts[] */
    /* Vin_mV = ((x * pa2_k_q16) >> 32) + pa2_off_mv, x = raw(PA2) / raw(VREFINT) in Q16.
     * Ratiometric, so it does not depend on the VREFINT value. */
    uint32_t pa2_k_q16;
    int16_t  pa2_off_mv;
    uint16_t pa2_resid_mv;                 /* max |residual| of the fit over pts[] */
    uint16_t vrefint_mv;                   /* VREFINT derived from the VDDA meter reading */
    int16_t  tmcu_offset_cdeg;             /* reference - typical formula, centi-degC */
    struct { uint32_t x_q16; uint16_t meter_mv, spread_lsb; } pts[4];   /* traceability */
    int64_t  saved_utc_us;                 /* 0 = wall time was invalid at save */
    uint32_t saved_boot;
    uint16_t vdda_meter_mv;                /* the reading behind vrefint_mv */
    int16_t  tmcu_ref_cdeg;                /* the reference behind tmcu_offset_cdeg */
    char     note[24];                     /* meter model / serial / operator */
} cal_t;                                   /* 96 bytes; on Flash zeros to 251, CRC at 252 */
#pragma pack(pop)

#define STORE_REC_LEN 256u                 /* Flash page per record */
#define STORE_CRC_OFF 252u

/* Shared scratch page (store.c): record writes, the journal page renderer (jobs.c) and the
 * FPGA loader's Flash reads (fpga_load.c). The main loop is single-threaded and none of
 * these uses calls another, so they never overlap. */
extern uint8_t store_page[256];

int  manifest_load(manifest_t *m);                 /* 0 = a valid copy (highest sequence) */
int  manifest_save(manifest_t *m);                 /* writes the older copy, sequence + 1 */
int  config_load(config_t *c);                     /* creates defaults (MAC from UID) if none */
int  config_save(config_t *c);
int  cal_load(cal_t *c);                           /* -1 = none: everything stays "uncal"/"est" */
int  cal_save(cal_t *c);                           /* only from the "cal save" console command */
void mac_from_uid(uint8_t mac[6]);

/* MON-10: what the external Flash holds, verified rather than assumed. store_scan() runs
 * once at boot (reads every record copy, the whole web image for its CRC, the manifest:
 * about 45 KiB of SPI reads); every record write refreshes its own entry afterwards, so
 * /api/id never reads Flash itself. */
#define WEB_MAGIC 0x3157524Du                      /* "MRW1": {magic, len, crc32c} + gzip */
#define WEB_MAX   (40u * 1024u - 12u)
enum { WEB_NONE = 0, WEB_OK = 1, WEB_BAD_CRC = 2 };
typedef struct {
    uint32_t jedec;                                /* 0x9F answer; 0 = not read yet */
    uint8_t  rec[3];                               /* manifest, config, cal: b0 copy A valid, b1 copy B valid */
    uint8_t  web;                                  /* WEB_* */
    uint32_t web_len;                              /* gzip bytes per the header (0 if none) */
    uint8_t  have_manifest, active;
    uint8_t  slot_state[2];                        /* SLOT_* of the manifest in use */
    uint32_t slot_len[2];
} flash_stat_t;
extern flash_stat_t flash_stat;
void     store_scan(void);

/* "MRS1" FPGA slot header (host/make_fpga_slot.py), 256 bytes before the .bit, CRC-32C of
 * bytes 0..251 at 252 like the records. The GD32 reads it for the slot it booted (2026-12-05
 * audit 07, finding 5: the FPGA's static LE/EBR words are built as 0, the real figures come
 * from the build record) and for the timing-gate verdict (finding 3). Offsets: 7 kind,
 * 8 bit length, 12 bit CRC-32C, 104 le16, 106 ebr8, 107 pll8, 108 timing flags, 110 setup
 * WNS ps (int32), 114 hold WNS ps (int32). Headers made before 2026-12-05 hold 0 there. */
#define SLOT_MAGIC   0x3153524Du                   /* "MRS1" */
#define SLOT_HDR_LEN 256u
enum { SLOT_KIND_RELEASE = 0, SLOT_KIND_TEST = 1, SLOT_KIND_DIAG = 2 };
#define SLOT_T_ACCEPTED 0x01u                      /* build record timing_accepted */
#define SLOT_T_INTERNAL 0x02u                      /* every clock domain met (setup and hold) */
#define SLOT_T_RGMII_IO 0x04u                      /* RGMII TX output delays constrained */
#define SLOT_T_WAIVED   0x08u                      /* accepted only with timing waivers (board-checked) */
typedef struct {                                   /* 8 B of SRAM (the WNS figures stay in Flash) */
    uint8_t  valid;                                /* magic + CRC ok, length and CRC match the manifest */
    uint8_t  kind, ebr, pll, timing, rsv;          /* SLOT_KIND_*, SLOT_T_* */
    uint16_t le;                                   /* 0 = not recorded (older header) */
} slot_info_t;
extern slot_info_t slot_info;                      /* of the slot booted; valid = 0 otherwise */
int slot_info_read(const manifest_slot_t *s, slot_info_t *o);   /* 0 = valid */
uint32_t flash_bytes_from_jedec(uint32_t jedec);   /* 2^(capacity byte) for 1 MiB..128 MiB, else 0 */

#endif
