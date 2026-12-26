/* MRV308_Rebuild - host unit tests for fw/main.c: boot sequence (docs/02 §4), slot selection,
 * trial confirmation, main-loop cadence, mailbox dispatch and the service console.
 * STATUS: written offline 2026-12-04, not compiled, not run. Plain C99, no framework:
 *   gcc -std=c99 -Wall -Wextra -O1 -I.. test_main.c -o test_main && ./test_main
 * (fw/test/run_tests.ps1 does this with gcc, clang or MSVC). Exit code 0 = all pass.
 *
 * main.c is #included with APP_NO_MAIN, so its statics (cfg, man, active, net_ctrl, ...) can be
 * reset between cases and inspected. Everything it calls is a model here: an FPGA register
 * file whose MAGIC/BUILD_ID answer depends on the image last loaded, two images with their
 * CRCs, a stored manifest whose writes can be made to fail, a PHY status, a one-datagram
 * mailbox, SNTP and calib recorders, a UART with an input string and an output log, a call
 * trace of the boot steps, and the clocks (hal_ms, board_us) advanced by the test.
 *
 *  M1  boot order (PHYs out of reset before the FPGA load, delays after it, network enabled
 *      before jobs/http init) and every register fpga_net_config writes; HTTP port default
 *  M2  slot selection: confirmed active; trial attempts counted and saved, 3rd attempt
 *      allowed, 4th not; CRC / load error / MAGIC / BUILD_ID failure marks FAILED and saves;
 *      the fallback slot must be CONFIRMED (a fallback trial is not booted); no manifest or
 *      no bootable slot -> service console only, nothing else started
 *  M3  PHY faults (ID, CLKOUT, delays) are logged and do not stop the boot
 *  M4  link_poll: NET_CTRL written only on change, link/speed/duplex bits, static flags
 *      kept, a speed code > 3 does not reach the FDX bit, an MDIO failure changes nothing
 *  M5  trial confirmation: needs DHCP (or static-only), an HTTP 2xx response (tcp_rx alone
 *      is not enough) and > 10 min uptime; saved once; a failed write is undone in RAM and
 *      retried after 60 s; a confirmed slot is never rewritten
 *  M6  mailbox: drained without an address or NTP server (iperf3 UDP connect reaches jobs),
 *      NTP answers go to SNTP only, server from DHCP or config, re-init on change
 *  M7  loop cadence: link every 250 ms, telemetry + confirmation every 1 s, every poll and
 *      the watchdog kick on every pass, across the hal_ms wrap
 *  M8  console: status, cal dispatch, help, empty lines, factory-rollback CONFIRM calls the
 *      reset exactly once (and nothing else does), overlong lines discarded whole, the
 *      63-character limit, backspace / DEL
 *  M9  console-only loop: only the console and the watchdog run */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define APP_NO_MAIN
#include "../main.c"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define BOARD_IP 0xC0A80132u
#define NTP1     0xC0A80101u
#define NTP2     0xC0A80102u
#define NTP3     0x0A000003u
#define PEER     0xC0A80164u

/* ===================================================================== models */
static uint32_t NOW;                      /* hal_ms */
static uint64_t US;                       /* board_us */
static char     TR[256];                  /* boot-step trace */
static char     OUT[8192];                /* UART output */
static const char *INP;                   /* UART input */
static int      RESETS;                   /* hal_factory_rollback_reset calls */
static int      WK_N, ID_N, EV_N, NP_N, HP_N, JP_N, TP_N, PS_N, JI_N, HI_N;
static uint8_t  R[0x2000];                /* FPGA register file, big-endian words */
static int      NC_W;                     /* writes of FR_NET_CTRL */
static uint16_t MP_A, MP_B;               /* mbx_ports */

typedef struct { uint32_t offset, crc, magic, build; int load_err; } img_t;
static img_t    IMG[2];
static int      CUR = -1;                 /* image in the FPGA */
static int      LOADS;

static manifest_t FM;                     /* the manifest in Flash */
static int      FM_VALID, SAVES, SAVE_FAIL;
static config_t CFG;

static phy_status_t PS;
static int      PS_ERR, PHY_ID_ERR, PHY_CLK_ERR, PHY_DLY_ERR;
static uint16_t DLY_TX, DLY_RX;

static struct { int full; uint8_t d[600]; size_t n; uint32_t ip; uint16_t pp, lp; } MB;
static int      TX_N; static uint32_t TX_IP; static uint16_t TX_PP, TX_LP; static size_t TX_LEN;
static int      UDP_N; static uint16_t UDP_LP; static size_t UDP_LEN; static uint32_t UDP_IP;
static int      SI_N, SP_N, SP_WANT, SR_N; static uint32_t SI_IP, SR_IP; static size_t SR_LEN;
static int      CAL_N; static char CAL_LINE[128];
static uint32_t HOK;                      /* http_ok_count */

telemetry_t tm;

static void tr(char c) { size_t n = strlen(TR); if (n + 1 < sizeof TR) { TR[n] = c; TR[n + 1] = 0; } }
static uint32_t r32(uint16_t a) { return (uint32_t)R[a] << 24 | (uint32_t)R[a + 1] << 16 | (uint32_t)R[a + 2] << 8 | R[a + 3]; }

/* hal */
void hal_init(void) { tr('h'); }
uint32_t hal_ms(void) { return NOW; }
void hal_delay_us(uint32_t us) { (void)us; }
void hal_wdt_start(void) { tr('w'); }
void hal_wdt_kick(void) { WK_N++; }
void hal_idle(void) { ID_N++; }
void hal_factory_rollback_reset(void) { RESETS++; }
void pin_phy_reset(int asserted) { tr(asserted ? 'R' : 'r'); }
void uart_puts(const char *s) { size_t n = strlen(OUT), k = strlen(s); if (n + k < sizeof OUT) memcpy(OUT + n, s, k + 1); }
int  uart_getc(void) { return (INP && *INP) ? (uint8_t)*INP++ : -1; }

/* FPGA */
int fpga_load_ps(uint32_t off, uint32_t len, uint32_t *crc)
{
    int i; (void)len; tr('L'); LOADS++; CUR = -1;
    for (i = 0; i < 2; i++) if (IMG[i].offset == off) {
        *crc = IMG[i].crc;
        if (IMG[i].load_err) return -1;
        CUR = i; return 0;
    }
    *crc = 0; return -1;
}
uint32_t fpga_rd32(uint16_t a)
{
    if (a == FR_MAGIC) return CUR >= 0 ? IMG[CUR].magic : 0xFFFFFFFFu;
    if (a == FR_BUILD_ID) return CUR >= 0 ? IMG[CUR].build : 0xFFFFFFFFu;
    return r32(a);
}
void fpga_write(uint16_t a, const uint8_t *b, size_t n) { memcpy(R + a, b, n); }
void fpga_wr32(uint16_t a, uint32_t v) { R[a] = (uint8_t)(v >> 24); R[a + 1] = (uint8_t)(v >> 16); R[a + 2] = (uint8_t)(v >> 8); R[a + 3] = (uint8_t)v; }
void fpga_wr16(uint16_t a, uint16_t v) { R[a] = (uint8_t)(v >> 8); R[a + 1] = (uint8_t)v; }
void fpga_wr8(uint16_t a, uint8_t v)
{
    R[a] = v;
    if (a == FR_NET_CTRL) { NC_W++; tr('N'); }
    if (a == FR_TCP_LISTEN) tr('S');
}
uint8_t fpga_events(void) { EV_N++; return 0; }

/* PHY */
int phy_check_id(unsigned phy) { tr('P'); return phy == PHY_ADDR_PORT1 ? PHY_ID_ERR : -1; }
int phy_clkout_25mhz(unsigned phy) { (void)phy; tr('O'); return PHY_CLK_ERR; }
int phy_set_delays(unsigned phy, uint16_t tx, uint16_t rx) { (void)phy; tr('D'); DLY_TX = tx; DLY_RX = rx; return PHY_DLY_ERR; }
int phy_status(unsigned phy, phy_status_t *s) { (void)phy; PS_N++; if (PS_ERR) return -1; *s = PS; return 0; }

/* store */
int manifest_load(manifest_t *m) { tr('m'); if (!FM_VALID) return -1; *m = FM; return 0; }
int manifest_save(manifest_t *m) { tr('s'); SAVES++;if (SAVE_FAIL > 0) { SAVE_FAIL--; return -1; } FM = *m; return 0; }
int config_load(config_t *c) { tr('c'); *c = CFG; return 0; }
int cal_load(cal_t *c) { tr('k'); memset(c, 0, sizeof *c); return -1; }
void store_scan(void) { tr('f'); }                   /* MON-10 Flash scan: after the records, before the FPGA */
slot_info_t slot_info;
static unsigned HDR_N; static uint32_t HDR_BUILD;      /* audit 07: header of the slot that booted */
int slot_info_read(const manifest_slot_t *s, slot_info_t *o) { HDR_N++; HDR_BUILD = s->build_id; memset(o, 0, sizeof *o); return -1; }

/* network, mailbox */
void netif_poll(slot_status_t s[NSLOTS]) { (void)s; NP_N++; }
int mbx_rx(uint8_t *buf, size_t max, size_t *len, uint32_t *ip, uint16_t *pport, uint16_t *lport)
{
    size_t n;
    if (!MB.full) return 0;
    n = MB.n < max ? MB.n : max;
    memcpy(buf, MB.d, n); *len = n; *ip = MB.ip; *pport = MB.pp; *lport = MB.lp; MB.full = 0;
    return 1;
}
int mbx_tx(uint32_t ip, uint16_t pport, uint16_t lport, const uint8_t *buf, size_t n)
{ (void)buf; TX_N++; TX_IP = ip; TX_PP = pport; TX_LP = lport; TX_LEN = n; return 0; }
void mbx_ports(uint16_t a, uint16_t b) { MP_A = a; MP_B = b; }

/* http, jobs, telemetry, sntp, calib */
void http_init(const config_t *c, const cal_t *k, const sntp_t *n) { (void)c; (void)k; (void)n; tr('H'); HI_N++; }
void http_poll(const slot_status_t s[NSLOTS]) { (void)s; HP_N++; }
uint32_t http_ok_count(void) { return HOK; }
void jobs_journal_mount(void) { tr('j'); }
uint32_t jobs_boot_id(void) { return 0x12345u; }
void jobs_init(uint32_t boot_id, sntp_t *n) { (void)boot_id; (void)n; tr('J'); JI_N++; }
void jobs_poll(const slot_status_t s[NSLOTS]) { (void)s; JP_N++; }
int jobs_on_udp(uint32_t ip, uint16_t pport, uint16_t lport, const uint8_t *p, size_t n)
{ (void)pport; (void)p; UDP_N++; UDP_IP = ip; UDP_LP = lport; UDP_LEN = n; return 1; }
void telemetry_init(void) { tr('T'); }
void telemetry_poll_1s(void) { TP_N++; }
uint64_t board_us(void) { return US; }
void sntp_init(sntp_t *s, uint32_t server_ip, uint64_t now) { (void)now; memset(s, 0, sizeof *s); s->server_ip = server_ip; SI_N++; SI_IP = server_ip; }
int sntp_poll(sntp_t *s, uint64_t now, uint64_t rnd, uint8_t pkt[SNTP_PKT_LEN])
{ (void)s; (void)now; (void)rnd; SP_N++; if (!SP_WANT) return 0; SP_WANT = 0; memset(pkt, 0x23, SNTP_PKT_LEN); return 1; }
sntp_err_t sntp_receive(sntp_t *s, const uint8_t *p, size_t n, uint32_t ip, uint16_t port, uint64_t t4)
{ (void)s; (void)p; (void)port; (void)t4; SR_N++; SR_IP = ip; SR_LEN = n; return SNTP_OK; }
int calib_command(const char *line, cal_t *c, const sntp_t *n)
{
    (void)c; (void)n;
    if (strncmp(line, "cal", 3) || (line[3] && line[3] != ' ')) return 0;
    CAL_N++; strncpy(CAL_LINE, line, sizeof CAL_LINE - 1); CAL_LINE[sizeof CAL_LINE - 1] = 0;
    return 1;
}

/* ===================================================================== helpers */
static void mk_slot(manifest_slot_t *s, int i, uint8_t state, uint8_t attempts)
{
    memset(s, 0, sizeof *s);
    s->offset = i ? PART_FPGA1 : PART_FPGA0; s->length = 0x30000u;
    s->crc32c = 0xC0C00000u + (uint32_t)i; s->build_id = 0xB0000000u + (uint32_t)i;
    s->phy_tx_delay = (uint16_t)(0x11 + i); s->phy_rx_delay = (uint16_t)(0x21 + i);
    s->state = state; s->boot_attempts = attempts;
}

/* fresh models and main.c statics; manifest: active slot a, states/attempts per slot */
static void setup(int a, uint8_t st0, uint8_t at0, uint8_t st1, uint8_t at1)
{
    int i;
    NOW = 1000; US = 5000000; TR[0] = 0; OUT[0] = 0; INP = 0;
    WK_N = ID_N = EV_N = NP_N = HP_N = JP_N = TP_N = PS_N = JI_N = HI_N = 0;
    memset(R, 0, sizeof R); NC_W = 0; MP_A = MP_B = 0;
    for (i = 0; i < 2; i++) {
        IMG[i].offset = i ? PART_FPGA1 : PART_FPGA0; IMG[i].crc = 0xC0C00000u + (uint32_t)i;
        IMG[i].magic = FPGA_MAGIC; IMG[i].build = 0xB0000000u + (uint32_t)i; IMG[i].load_err = 0;
    }
    CUR = -1; LOADS = 0;
    memset(&FM, 0, sizeof FM); FM.magic = MANIFEST_MAGIC; FM.active = (uint8_t)a;
    mk_slot(&FM.slot[0], 0, st0, at0); mk_slot(&FM.slot[1], 1, st1, at1);
    FM_VALID = 1; SAVES = 0; SAVE_FAIL = 0;
    memset(&CFG, 0, sizeof CFG);
    CFG.mac[0] = 0x02; CFG.mac[1] = 0x11; CFG.mac[2] = 0x22; CFG.mac[3] = 0x33; CFG.mac[4] = 0x44; CFG.mac[5] = 0x55;
    CFG.static_ip = 0xC0A80A0Au; CFG.static_mask = 0xFFFFFF00u; CFG.static_gw = 0xC0A80A01u;
    memset(&PS, 0, sizeof PS); PS_ERR = PHY_ID_ERR = PHY_CLK_ERR = PHY_DLY_ERR = 0; DLY_TX = DLY_RX = 0;
    memset(&MB, 0, sizeof MB);
    TX_N = 0; TX_IP = 0; TX_PP = TX_LP = 0; TX_LEN = 0; UDP_N = 0; UDP_LP = 0; UDP_LEN = 0; UDP_IP = 0;
    SI_N = SP_N = SP_WANT = SR_N = 0; SI_IP = SR_IP = 0; SR_LEN = 0; CAL_N = 0; CAL_LINE[0] = 0; HOK = 0;
    memset(&tm, 0, sizeof tm);
    /* main.c statics */
    memset(&cfg, 0, sizeof cfg); memset(&man, 0, sizeof man); memset(&ntp, 0, sizeof ntp);
    active = -1; net_ctrl = 0; ntp_started = 0; confirm_wait = 0; t_link = t_tele = t_confirm_retry = 0;
}

static void run_ms(uint32_t n) { while (n--) { NOW++; US += 1000; app_step(); } }
static void con(const char *s) { OUT[0] = 0; INP = s; while (*INP) app_console_step(); }
static void udp_in(uint32_t ip, uint16_t pp, uint16_t lp, size_t n) { MB.full = 1; MB.ip = ip; MB.pp = pp; MB.lp = lp; MB.n = n; memset(MB.d, 0x5A, n); }

/* ===================================================================== tests */
static void m1_boot_order_and_registers(void)
{
    int r;
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0);
    CFG.net_flags = 0xFF;                                  /* only the two static bits are config */
    HDR_N = 0;
    r = app_boot();
    CHECK(r == 0 && app_active_slot() == 0, "boot r=%d active=%d", r, app_active_slot());
    CHECK(strcmp(TR, "hwjckfRrmLPODTSNJH") == 0, "boot order %s", TR);
    CHECK(HDR_N == 1 && HDR_BUILD == FM.slot[0].build_id, "audit 07: the booted slot's header read once (%u)", HDR_N);
    CHECK(SAVES == 0 && LOADS == 1, "confirmed slot: no manifest write (%d), one load (%d)", SAVES, LOADS);
    CHECK(DLY_TX == 0x11 && DLY_RX == 0x21, "slot 0 delays %x/%x", DLY_TX, DLY_RX);
    CHECK(memcmp(R + FR_MAC_HI, CFG.mac, 6) == 0, "MAC");
    CHECK(r32(FR_STATIC_IP) == CFG.static_ip && r32(FR_STATIC_MASK) == CFG.static_mask && r32(FR_STATIC_GW) == CFG.static_gw, "static address");
    CHECK(R[FR_BOOT_COUNT] == 0x23 && R[FR_BOOT_COUNT + 1] == 0x45, "boot count = low 16 bits of the boot id");
    CHECK(r32(FR_TCP_PORTS) == ((80u << 16) | 5201u), "ports %08x", r32(FR_TCP_PORTS));
    CHECK(r32(FR_TCP_IDLE) == ((5000u << 16) | 30000u) && r32(FR_TCP_RTO) == ((200u << 16) | (6u << 8)), "TCP timers");
    CHECK(MP_A == MBX_NTP_PORT && MP_B == 0, "mailbox ports %u/%u", MP_A, MP_B);
    CHECK(R[FR_TCP_LISTEN] == 0x03, "listen %02x", R[FR_TCP_LISTEN]);
    CHECK(R[FR_NET_CTRL] == (NET_EN | NET_STATIC_FB | NET_STATIC_ONLY) && NC_W == 1, "NET_CTRL %02x (%d writes)", R[FR_NET_CTRL], NC_W);
    CHECK(JI_N == 1 && HI_N == 1 && RESETS == 0, "jobs/http init once, no reset");

    setup(0, SLOT_CONFIRMED, 0, SLOT_EMPTY, 0); CFG.http_port = 8080;
    (void)app_boot();
    CHECK(r32(FR_TCP_PORTS) == ((8080u << 16) | 5201u), "configured HTTP port %08x", r32(FR_TCP_PORTS));
}

static void m2_slot_selection(void)
{
    int r;
    /* trial active: attempts counted and saved BEFORE the load */
    setup(1, SLOT_CONFIRMED, 0, SLOT_TRIAL, 0);
    r = app_boot();
    CHECK(r == 0 && active == 1 && FM.slot[1].boot_attempts == 1 && FM.slot[1].state == SLOT_TRIAL && SAVES == 1, "trial 1st attempt: r=%d a=%d att=%u saves=%d", r, active, FM.slot[1].boot_attempts, SAVES);
    CHECK(strstr(TR, "msL") == TR + strlen("hwjckfRr"), "attempt written before the load: %s", TR);
    setup(1, SLOT_CONFIRMED, 0, SLOT_TRIAL, 2);
    r = app_boot();
    CHECK(r == 0 && active == 1 && FM.slot[1].boot_attempts == 3, "3rd attempt allowed: a=%d att=%u", active, FM.slot[1].boot_attempts);
    setup(1, SLOT_CONFIRMED, 0, SLOT_TRIAL, 3);
    r = app_boot();
    CHECK(r == 0 && active == 0 && FM.slot[1].boot_attempts == 3 && FM.slot[1].state == SLOT_TRIAL && SAVES == 0 && LOADS == 1,
          "4th attempt refused, confirmed slot 0 booted: a=%d att=%u saves=%d loads=%d", active, FM.slot[1].boot_attempts, SAVES, LOADS);

    /* CRC mismatch -> FAILED, saved, confirmed fallback booted */
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); IMG[0].crc ^= 1;
    r = app_boot();
    CHECK(r == 0 && active == 1 && FM.slot[0].state == SLOT_FAILED && SAVES == 1 && LOADS == 2, "CRC fail: a=%d st0=%u saves=%d", active, FM.slot[0].state, SAVES);
    CHECK(DLY_TX == 0x12 && DLY_RX == 0x22, "fallback slot's delays");
    /* load error */
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); IMG[0].load_err = 1;
    r = app_boot();
    CHECK(r == 0 && active == 1 && FM.slot[0].state == SLOT_FAILED, "load error: a=%d st0=%u", active, FM.slot[0].state);
    /* MAGIC / BUILD_ID */
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); IMG[0].magic = 0x12345678u;
    r = app_boot();
    CHECK(r == 0 && active == 1 && FM.slot[0].state == SLOT_FAILED, "MAGIC: a=%d st0=%u", active, FM.slot[0].state);
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); IMG[0].build ^= 0x100;
    r = app_boot();
    CHECK(r == 0 && active == 1 && FM.slot[0].state == SLOT_FAILED, "BUILD_ID: a=%d st0=%u", active, FM.slot[0].state);

    /* the fallback must be CONFIRMED (docs/02 §4 step 5): a trial fallback is not booted */
    setup(0, SLOT_CONFIRMED, 0, SLOT_TRIAL, 0); IMG[0].crc ^= 1;
    r = app_boot();
    CHECK(r < 0 && active == -1 && LOADS == 1 && FM.slot[1].boot_attempts == 0 && FM.slot[1].state == SLOT_TRIAL,
          "trial fallback not booted: r=%d a=%d loads=%d att=%u", r, active, LOADS, FM.slot[1].boot_attempts);
    CHECK(JI_N == 0 && HI_N == 0 && NC_W == 0 && strstr(OUT, "service console only") != NULL, "nothing started, console only");
    setup(0, SLOT_TRIAL, 3, SLOT_FAILED, 0);
    r = app_boot();
    CHECK(r < 0 && LOADS == 0, "no bootable slot: r=%d loads=%d", r, LOADS);
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); FM_VALID = 0;
    r = app_boot();
    CHECK(r < 0 && LOADS == 0 && strcmp(TR, "hwjckfRrm") == 0 && strstr(OUT, "no valid manifest") != NULL, "no manifest: r=%d trace %s", r, TR);
    setup(0, SLOT_EMPTY, 0, SLOT_WRITTEN, 0);
    r = app_boot();
    CHECK(r < 0 && LOADS == 0, "EMPTY/WRITTEN slots are not booted");
    CHECK(RESETS == 0, "boot never resets");
}

static void m3_phy_faults(void)
{
    int r;
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); PHY_ID_ERR = 1;
    r = app_boot();
    CHECK(r == 0 && strstr(TR, "D") == NULL && strstr(OUT, "ID mismatch") != NULL && JI_N == 1, "ID fault: r=%d %s", r, TR);
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); PHY_CLK_ERR = 1; PHY_DLY_ERR = 1;
    r = app_boot();
    CHECK(r == 0 && strstr(OUT, "CLKOUT") != NULL && strstr(OUT, "delay write") != NULL && HI_N == 1, "CLKOUT/delay faults logged, boot goes on");
}

static void m4_link_poll(void)
{
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); CFG.net_flags = NET_STATIC_FB;
    (void)app_boot();
    CHECK(R[FR_NET_CTRL] == 0x03 && NC_W == 1, "initial NET_CTRL %02x", R[FR_NET_CTRL]);
    PS.link = 1; PS.speed = 2; PS.full_duplex = 1; PS.raw = 0x2D0C;
    run_ms(1);
    CHECK(R[FR_NET_CTRL] == 0x6B && NC_W == 2 && tm.phy_ok && tm.link == 1 && tm.speed == 2 && tm.fdx == 1 && tm.phy_raw == 0x2D0C,
          "link up 1000/FD: %02x (%d writes)", R[FR_NET_CTRL], NC_W);
    run_ms(1000);
    CHECK(NC_W == 2, "unchanged status: no write (%d)", NC_W);
    PS.link = 0; PS.speed = 0; PS.full_duplex = 0;
    run_ms(250);
    CHECK(R[FR_NET_CTRL] == 0x03 && NC_W == 3 && tm.link == 0, "link down: %02x", R[FR_NET_CTRL]);
    PS.link = 1; PS.speed = 7; PS.full_duplex = 0;
    run_ms(250);
    CHECK(R[FR_NET_CTRL] == 0x3B && !(R[FR_NET_CTRL] & NET_FDX), "speed code 7 masked: %02x", R[FR_NET_CTRL]);
    PS_ERR = 1; PS.link = 0;
    run_ms(250);
    CHECK(tm.phy_ok == 0 && tm.link == 1 && R[FR_NET_CTRL] == 0x3B && NC_W == 4, "MDIO failure changes nothing: ok=%u link=%u nc=%02x", tm.phy_ok, tm.link, R[FR_NET_CTRL]);
}

static void boot_trial(uint8_t net_flags)
{
    setup(1, SLOT_CONFIRMED, 0, SLOT_TRIAL, 0); CFG.net_flags = net_flags;
    (void)app_boot();                                     /* attempts -> 1, one save */
    SAVES = 0;
}

static void m5_confirmation(void)
{
    /* the normal case, and its timing */
    boot_trial(0); tm.addr_source = 1; HOK = 1; US = 590000000ull;
    run_ms(1500);
    CHECK(FM.slot[1].state == SLOT_TRIAL && SAVES == 0, "9.8 min: not yet");
    US = 600000000ull;
    run_ms(1000);
    CHECK(FM.slot[1].state == SLOT_CONFIRMED && FM.slot[1].boot_attempts == 0 && FM.active == 1 && SAVES == 1 &&
          FM.slot[0].state == SLOT_CONFIRMED, "confirmed after 10 min: st=%u att=%u saves=%d", FM.slot[1].state, FM.slot[1].boot_attempts, SAVES);
    CHECK(strstr(OUT, "trial image confirmed") != NULL, "logged");
    run_ms(5000);
    CHECK(SAVES == 1, "written once (%d)", SAVES);

    /* TCP traffic is not an HTTP success */
    boot_trial(0); tm.addr_source = 1; HOK = 0; tm.c[12].total = 100000; US = 700000000ull;
    run_ms(3000);
    CHECK(FM.slot[1].state == SLOT_TRIAL && SAVES == 0, "tcp_rx without a 2xx response: not confirmed");
    HOK = 1; run_ms(1000);
    CHECK(FM.slot[1].state == SLOT_CONFIRMED, "then the first 2xx response confirms");

    /* address: no address, static fallback (not configured static-only) */
    boot_trial(NET_STATIC_FB); tm.addr_source = 0; HOK = 1; US = 700000000ull;
    run_ms(2000);
    CHECK(FM.slot[1].state == SLOT_TRIAL, "no address: not confirmed");
    tm.addr_source = 2; run_ms(2000);
    CHECK(FM.slot[1].state == SLOT_TRIAL && SAVES == 0, "static fallback is not DHCP bound: not confirmed");
    boot_trial(NET_STATIC_ONLY); tm.addr_source = 2; HOK = 1; US = 700000000ull;
    run_ms(1000);
    CHECK(FM.slot[1].state == SLOT_CONFIRMED, "static-only configuration with its static address: confirmed");

    /* a failed write: undone in RAM, retried after 60 s, then once */
    boot_trial(0); tm.addr_source = 1; HOK = 1; US = 700000000ull; SAVE_FAIL = 1; OUT[0] = 0;
    run_ms(1000);
    CHECK(SAVES == 1 && FM.slot[1].state == SLOT_TRIAL && FM.slot[1].boot_attempts == 1, "write failed: Flash keeps the trial");
    CHECK(man.slot[1].state == SLOT_TRIAL && man.slot[1].boot_attempts == 1 && man.active == 1, "RAM copy undone: st=%u att=%u", man.slot[1].state, man.slot[1].boot_attempts);
    CHECK(strstr(OUT, "manifest write failed") != NULL, "failure logged");
    run_ms(58000);
    CHECK(SAVES == 1, "no retry within 60 s (%d)", SAVES);
    run_ms(2000);
    CHECK(SAVES == 2 && FM.slot[1].state == SLOT_CONFIRMED && FM.slot[1].boot_attempts == 0, "retried after 60 s: saves=%d st=%u", SAVES, FM.slot[1].state);
    run_ms(5000);
    CHECK(SAVES == 2, "then never again (%d)", SAVES);

    /* a confirmed slot is never rewritten */
    setup(0, SLOT_CONFIRMED, 0, SLOT_TRIAL, 1); (void)app_boot();
    tm.addr_source = 1; HOK = 5; US = 900000000ull;
    run_ms(3000);
    CHECK(SAVES == 0 && FM.slot[1].state == SLOT_TRIAL && FM.slot[1].boot_attempts == 1, "confirmed boot: no writes (%d), other slot untouched", SAVES);
}

static void m6_mailbox(void)
{
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); (void)app_boot();
    /* no address, no NTP server: an iperf3 UDP connect still reaches jobs.c */
    udp_in(PEER, 40000, 5201, 4);
    run_ms(1);
    CHECK(UDP_N == 1 && UDP_LP == 5201 && UDP_LEN == 4 && UDP_IP == PEER && !MB.full, "UDP connect to jobs without NTP: n=%d lp=%u", UDP_N, UDP_LP);
    CHECK(SI_N == 0 && SP_N == 0, "SNTP not started without an address");
    udp_in(NTP1, 123, MBX_NTP_PORT, 48);
    run_ms(1);
    CHECK(!MB.full && SR_N == 0 && UDP_N == 1, "NTP-port datagram before SNTP start: dropped, not sent to jobs");

    /* address + DHCP option 42 */
    tm.ip = BOARD_IP; tm.ntp = NTP1;
    run_ms(1);
    CHECK(SI_N == 1 && SI_IP == NTP1 && ntp.server_ip == NTP1, "SNTP started with the DHCP server");
    SP_WANT = 1; run_ms(1);
    CHECK(TX_N == 1 && TX_IP == NTP1 && TX_PP == 123 && TX_LP == MBX_NTP_PORT && TX_LEN == SNTP_PKT_LEN, "request: %d to %08x:%u from %u len %u",
          TX_N, (unsigned)TX_IP, TX_PP, TX_LP, (unsigned)TX_LEN);
    udp_in(NTP1, 123, MBX_NTP_PORT, 48);
    run_ms(1);
    CHECK(SR_N == 1 && SR_IP == NTP1 && SR_LEN == 48 && UDP_N == 1, "answer to SNTP only");
    udp_in(PEER, 40001, 5201, 4);
    run_ms(1);
    CHECK(UDP_N == 2 && SR_N == 1, "other ports to jobs");
    udp_in(PEER, 40001, 5201, 200);
    run_ms(1);
    CHECK(UDP_N == 3 && UDP_LEN == sizeof mbuf, "a long datagram is cut to the buffer (%u)", (unsigned)UDP_LEN);
    run_ms(10);
    CHECK(SI_N == 1, "no re-init while the server is unchanged");
    tm.ntp = NTP2; run_ms(1);
    CHECK(SI_N == 2 && SI_IP == NTP2, "new DHCP server: re-init");
    cfg.ntp_server = NTP3; run_ms(1);
    CHECK(SI_N == 3 && SI_IP == NTP3, "configured server wins over DHCP");
    run_ms(5);
    CHECK(SI_N == 3, "stable");
    tm.ip = 0; SP_N = 0; run_ms(5);
    CHECK(SP_N == 0, "address lost: no requests");
    udp_in(NTP3, 123, MBX_NTP_PORT, 48); run_ms(1);
    CHECK(SR_N == 2 && !MB.full, "late answer still delivered");
}

static void m7_cadence(void)
{
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); NOW = 0;
    (void)app_boot();
    run_ms(3000);
    CHECK(PS_N == 12 && TP_N == 3, "3 s: link polls %d (12), telemetry %d (3)", PS_N, TP_N);
    CHECK(EV_N == 3000 && NP_N == 3000 && HP_N == 3000 && JP_N == 3000 && WK_N == 3000 && ID_N == 3000, "every pass: %d %d %d %d %d %d", EV_N, NP_N, HP_N, JP_N, WK_N, ID_N);
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); NOW = 0xFFFFFE00u;
    (void)app_boot();
    run_ms(2000);
    CHECK(PS_N == 8 && TP_N == 2, "across the hal_ms wrap: link %d (8), telemetry %d (2)", PS_N, TP_N);
}

static void m8_console(void)
{
    char buf[128]; int k;
    setup(0, SLOT_CONFIRMED, 0, SLOT_CONFIRMED, 0); (void)app_boot();
    con("status\r");
    CHECK(strstr(OUT, "fpga: running") != NULL, "status: %s", OUT);
    con("cal show\r\n");
    CHECK(CAL_N == 1 && strcmp(CAL_LINE, "cal show") == 0 && strstr(OUT, "commands:") == NULL, "cal dispatch '%s'", CAL_LINE);
    con("hello\r");
    CHECK(strstr(OUT, "commands:") != NULL, "unknown -> help");
    con("\r\n\r\n");
    CHECK(OUT[0] == 0, "empty lines print nothing: '%s'", OUT);
    {   /* MON-04 Pico heartbeat: taken by fw/pico.c, never echoed, never a command */
        const char *body = "@pico w-1 125000000 1 5 100"; unsigned s = 0; const char *q; uint32_t ok0 = pico.ok, bad0 = pico.bad;
        for (q = body; *q; q++) s += (unsigned char)*q;
        snprintf(buf, sizeof buf, "%s *%02X\r", body, s & 0xFFu);
        con(buf);
        CHECK(OUT[0] == 0 && CAL_N == 1 && pico.ok == ok0 + 1 && pico_present(NOW), "heartbeat: silent, recorded: '%s'", OUT);
        con("@pico w-1 125000000 1 5 100 *00\r");
        CHECK(OUT[0] == 0 && pico.bad == bad0 + 1, "bad heartbeat: silent, counted as rejected: '%s'", OUT);
        con("@picostatus\r");
        CHECK(strstr(OUT, "commands:") != NULL, "'@pico' without the space is not a heartbeat");
    }
    con("factory-rollback confirm\r");
    CHECK(RESETS == 0 && strstr(OUT, "commands:") != NULL, "wrong case: no reset");
    con("factory-rollback CONFIRM\r");
    CHECK(RESETS == 1 && strstr(OUT, "factory package") != NULL, "rollback: reset once (%d)", RESETS);

    /* overlong lines are discarded whole */
    strcpy(buf, "cal clear");
    for (k = 9; k < 75; k++) buf[k] = ' ';
    buf[75] = 'x'; buf[76] = '\r'; buf[77] = 0;
    con(buf);
    CHECK(CAL_N == 1 && strstr(OUT, "line too long") != NULL, "overlong: not executed (cal %d): %s", CAL_N, OUT);
    con("status\r");
    CHECK(strstr(OUT, "fpga: running") != NULL && strstr(OUT, "too long") == NULL, "next line normal");
    strcpy(buf, "cal note ");
    for (k = 9; k < 63; k++) buf[k] = 'y';
    buf[63] = '\r'; buf[64] = 0;
    con(buf);
    CHECK(CAL_N == 2 && strlen(CAL_LINE) == 63, "63 characters accepted (%u)", (unsigned)strlen(CAL_LINE));
    strcpy(buf, "cal note ");
    for (k = 9; k < 64; k++) buf[k] = 'y';
    buf[64] = '\r'; buf[65] = 0;
    con(buf);
    CHECK(CAL_N == 2 && strstr(OUT, "too long") != NULL, "64 characters refused");
    for (k = 0; k < 70; k++) buf[k] = 'z';
    for (; k < 80; k++) buf[k] = 0x08;
    buf[80] = '\r'; buf[81] = 0;
    con(buf);
    CHECK(strstr(OUT, "too long") != NULL, "backspace does not rescue an overflowed line");

    /* backspace and DEL */
    con("statux\bs\r");
    CHECK(strstr(OUT, "fpga: running") != NULL, "backspace: %s", OUT);
    con("\x7f\x7f" "stat\x7f" "tus\r");
    CHECK(strstr(OUT, "fpga: running") != NULL, "DEL, and on an empty line: %s", OUT);
    con("factory-rollback CONFIRMX\b\r");
    CHECK(RESETS == 2, "edited rollback line works too (%d)", RESETS);
}

static void m9_console_only(void)
{
    int r;
    setup(0, SLOT_FAILED, 0, SLOT_FAILED, 0);
    r = app_boot();
    CHECK(r < 0 && app_active_slot() == -1, "console only");
    con("status\r");
    CHECK(strstr(OUT, "fpga: not configured") != NULL, "status: %s", OUT);
    CHECK(WK_N > 0 && WK_N == ID_N && NP_N == 0 && HP_N == 0 && JP_N == 0 && TP_N == 0 && PS_N == 0 && EV_N == 0,
          "only console + watchdog: wk=%d np=%d", WK_N, NP_N);
}

int main(void)
{
    m1_boot_order_and_registers(); m2_slot_selection(); m3_phy_faults(); m4_link_poll();
    m5_confirmation(); m6_mailbox(); m7_cadence(); m8_console(); m9_console_only();
    CHECK(RESETS == 2, "software reset only from the two rollback commands (%d)", RESETS);
    printf("test_main: %d checks, %d failures -> %s\n", checks, fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
