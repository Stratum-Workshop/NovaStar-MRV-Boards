/* MRV308_Rebuild - GD32 application: boot sequence (docs/02 §4) and main loop.
 * STATUS: written offline 2026-12-03, not compiled, not run.
 * Host unit tests: fw/test/test_main.c M1-M9 (written 2026-12-04, not compiled, not run);
 * it #includes this file with APP_NO_MAIN defined and drives app_boot() / app_step() (app.h).
 *
 * Boot order differs from an earlier draft of docs/02 §4 in one point: the FPGA's 25 MHz
 * reference is U6's CLKOUT (E1), so the PHYs leave reset BEFORE the FPGA is configured.
 * The RGMII delays are written after that last PHY reset (NET-03).
 *
 * Never use a software reset here except for the deliberate factory rollback: the factory
 * bootloader copies the external factory package over this application when SWRSTF is set
 * (docs/02 §1.2). Intentional restarts use the watchdog. */
#include "app.h"
#include "hal.h"
#include "fpga_link.h"
#include "fpga_load.h"
#include "mdio.h"
#include "spiflash.h"
#include "store.h"
#include "netif.h"
#include "http.h"
#include "jobs.h"
#include "telemetry.h"
#include "sntp.h"
#include "calib.h"
#include "pico.h"
#include <string.h>

#ifndef FW_VERSION_STR
#define FW_VERSION_STR "0.0-dev"
#endif

#define CONFIRM_UPTIME_US   600000000ull             /* docs/02 §4 step 10: 10 min */
#define CONFIRM_RETRY_MS    60000u                   /* after a failed manifest write */

static config_t      cfg;
static cal_t         cal;
static manifest_t    man;
static sntp_t        ntp;
static slot_status_t st[NSLOTS];
static int           active = -1;
static uint8_t       net_ctrl;
static uint8_t       ntp_started;
static uint8_t       mbuf[64];                       /* NTP 48 B, iperf3 UDP connect 4 B */
static uint32_t      t_link, t_tele, t_confirm_retry;
static uint8_t       confirm_wait;                    /* a manifest write failed: retry later */

static void log_s(const char *s) { uart_puts(s); uart_puts("\r\n"); }

int app_active_slot(void) { return active; }

/* ------------------------------------------------------------------ boot steps */
static void phy_reset_pulse(void)
{
    pin_phy_reset(1); hal_delay_us(20000);
    pin_phy_reset(0); hal_delay_us(150000);             /* CLKOUT running before FPGA PLL lock */
}

/* docs/02 §4 steps 5-7. The active slot may be confirmed or a trial with < 3 attempts; the
 * fallback must be CONFIRMED. (A fallback trial used to be booted too, so an abandoned or
 * never-confirmed image could come back when the confirmed one failed.) test_main.c M2 */
static int boot_fpga(void)
{
    int order[2], i;
    if (manifest_load(&man)) { log_s("boot: no valid manifest"); return -1; }
    order[0] = man.active & 1; order[1] = !order[0];
    for (i = 0; i < 2; i++) {
        manifest_slot_t *s = &man.slot[order[i]];
        uint32_t crc, magic, build;
        int ok = s->state == SLOT_CONFIRMED || (i == 0 && s->state == SLOT_TRIAL && s->boot_attempts < 3);
        if (!ok) continue;
        if (s->state == SLOT_TRIAL) { s->boot_attempts++; (void)manifest_save(&man); }
        if (fpga_load_ps(s->offset, s->length, &crc) || crc != s->crc32c) {
            log_s("boot: bitstream read/CRC failed"); s->state = SLOT_FAILED; (void)manifest_save(&man); continue;
        }
        hal_delay_us(50000);
        magic = fpga_rd32(FR_MAGIC); build = fpga_rd32(FR_BUILD_ID);
        if (magic == FPGA_MAGIC && build == s->build_id) {
            active = order[i];
            if (slot_info_read(s, &slot_info)) log_s("boot: slot header missing or not matching (LE/EBR, timing gate unknown)");
            else if (slot_info.kind == SLOT_KIND_DIAG) log_s("boot: DIAGNOSTIC image - timing not accepted");
            return 0;
        }
        log_s("boot: FPGA did not answer with the expected MAGIC/BUILD_ID");
        s->state = SLOT_FAILED; (void)manifest_save(&man);
    }
    return -2;
}

static int phy_init(void)
{
    const manifest_slot_t *s = &man.slot[active];
    if (phy_check_id(PHY_ADDR_PORT1)) { log_s("phy: ID mismatch at MDIO 2"); return -1; }
    if (phy_clkout_25mhz(PHY_ADDR_PORT1)) log_s("phy: CLKOUT is not 25 MHz (FPGA reference!)");
    if (phy_set_delays(PHY_ADDR_PORT1, s->phy_tx_delay, s->phy_rx_delay)) { log_s("phy: delay write/read-back failed"); return -2; }
    return 0;
}

static void fpga_net_config(void)
{
    uint8_t b[8];
    b[0] = cfg.mac[0]; b[1] = cfg.mac[1]; b[2] = cfg.mac[2]; b[3] = cfg.mac[3]; b[4] = cfg.mac[4]; b[5] = cfg.mac[5];
    fpga_write(FR_MAC_HI, b, 6);
    fpga_wr32(FR_STATIC_IP, cfg.static_ip); fpga_wr32(FR_STATIC_MASK, cfg.static_mask); fpga_wr32(FR_STATIC_GW, cfg.static_gw);
    fpga_wr16(FR_BOOT_COUNT, (uint16_t)jobs_boot_id());
    fpga_wr32(FR_TCP_PORTS, ((uint32_t)(cfg.http_port ? cfg.http_port : 80u) << 16) | 5201u);
    fpga_wr32(FR_TCP_IDLE, (5000u << 16) | 30000u);
    fpga_wr32(FR_TCP_RTO, (200u << 16) | (6u << 8));
    mbx_ports(MBX_NTP_PORT, 0);
    fpga_wr8(FR_TCP_LISTEN, 0x03);                        /* HTTP + iperf3 */
    net_ctrl = NET_EN | (cfg.net_flags & (NET_STATIC_FB | NET_STATIC_ONLY));
    fpga_wr8(FR_NET_CTRL, net_ctrl);                      /* releases the network reset */
}

static void link_poll(void)
{
    phy_status_t ps; uint8_t nc;
    tm.phy_ok = (uint8_t)(phy_status(PHY_ADDR_PORT1, &ps) == 0);
    if (!tm.phy_ok) return;
    tm.link = ps.link; tm.speed = ps.speed; tm.fdx = ps.full_duplex; tm.phy_raw = ps.raw;
    nc = (uint8_t)((net_ctrl & ~(NET_LINK | (3u << NET_SPEED_SHIFT) | NET_FDX)) |
                   (ps.link ? NET_LINK : 0) | (uint8_t)((ps.speed & 3u) << NET_SPEED_SHIFT) | (ps.full_duplex ? NET_FDX : 0));
    if (nc != net_ctrl) { net_ctrl = nc; fpga_wr8(FR_NET_CTRL, net_ctrl); }
}

/* docs/02 §4 step 10: the address the configuration asks for (DHCP bound, or the static
 * address of a static-only configuration), one successful HTTP request, 10 min uptime.
 * "One successful HTTP request" used to be "any TCP segment received" (counter tcp_rx), and
 * a static fallback address counted as DHCP. A failed manifest write used to leave the
 * slot confirmed in RAM only: it was never retried and the image rolled back after three
 * boots. It is now retried every minute. test_main.c M5 */
static void confirm_trial(void)
{
    manifest_slot_t *s = &man.slot[active];
    int addr_ok = tm.addr_source == 1 || (tm.addr_source == 2 && (cfg.net_flags & NET_STATIC_ONLY));
    if (s->state != SLOT_TRIAL || !addr_ok || http_ok_count() == 0 || board_us() <= CONFIRM_UPTIME_US) return;
    if (confirm_wait && hal_ms() - t_confirm_retry < CONFIRM_RETRY_MS) return;
    {
        uint8_t old_attempts = s->boot_attempts, old_active = man.active;
        s->state = SLOT_CONFIRMED; s->boot_attempts = 0; man.active = (uint8_t)active;
        if (!manifest_save(&man)) { confirm_wait = 0; log_s("boot: trial image confirmed"); return; }
        s->state = SLOT_TRIAL; s->boot_attempts = old_attempts; man.active = old_active;  /* undo in RAM */
        confirm_wait = 1; t_confirm_retry = hal_ms();
        log_s("boot: manifest write failed, trial not yet confirmed");
    }
}

/* NTP requests need an address and a server; the mailbox is drained ALWAYS. It used to be
 * read only when an NTP server was known, so without one (static address, no option 42)
 * an iperf3 UDP connect datagram never reached jobs.c and every UDP server test failed.
 * test_main.c M6 */
static void ntp_service(void)
{
    uint8_t pkt[SNTP_PKT_LEN];
    uint32_t server = cfg.ntp_server ? cfg.ntp_server : tm.ntp;       /* config, else DHCP option 42 */
    uint32_t ip; uint16_t pp, lp; size_t n;
    if (tm.ip != 0 && server != 0) {
        if (!ntp_started || ntp.server_ip != server) { sntp_init(&ntp, server, board_us()); ntp_started = 1; }
        if (sntp_poll(&ntp, board_us(), ((uint64_t)hal_ms() << 32) ^ tm.c[0].last_raw ^ 0x5DEECE66Dull, pkt))
            (void)mbx_tx(server, 123, MBX_NTP_PORT, pkt, sizeof pkt);
    }
    /* mailbox: NTP answers here, iperf3 UDP connect messages to jobs */
    if (mbx_rx(mbuf, sizeof mbuf, &n, &ip, &pp, &lp)) {
        uint64_t t4 = board_us();      /* poll latency (< loop time) adds to the offset error */
        if (lp == MBX_NTP_PORT) { if (ntp_started) (void)sntp_receive(&ntp, mbuf, n, ip, pp, t4); }
        else (void)jobs_on_udp(ip, pp, lp, mbuf, n);
    }
}

/* Service console. A line longer than the buffer is discarded whole: it used to be cut to
 * 63 characters and executed, so the start of an overlong line ran as a command. Backspace
 * (0x08, 0x7F) edits the line. test_main.c M8 */
static void console_poll(void)
{
    static char line[64]; static uint8_t n, ovf;
    int c = uart_getc();
    if (c < 0) return;
    if (c == 0x08 || c == 0x7F) { if (n && !ovf) line[--n] = 0; return; }
    if (c != '\r' && c != '\n') {
        if ((size_t)n + 1u < sizeof line) { line[n++] = (char)c; line[n] = 0; } else ovf = 1;
        return;
    }
    if (ovf) { log_s("console: line too long, ignored"); n = 0; ovf = 0; line[0] = 0; return; }
    if (!n) return;
    if (pico_line(line, hal_ms())) { }                            /* "@pico ..." heartbeat (fw/pico.c), silent */
    else if (calib_command(line, &cal, &ntp)) { }                  /* "cal ..." (fw/calib.c) */
    else if (!strcmp(line, "status")) log_s(active >= 0 ? "fpga: running" : "fpga: not configured");
    else if (!strcmp(line, "factory-rollback CONFIRM")) {
        /* Deliberate: the bootloader sees SWRSTF and restores the factory package from
         * external Flash 0x101000 (docs/02 §5.2). Inferred from disassembly - test once
         * under supervision before relying on it. */
        log_s("rollback: software reset -> factory package");
        hal_delay_us(10000);
        hal_factory_rollback_reset();
    } else log_s("commands: status | cal [show|vdda|pa2|check|tmcu|note|clear|save] | factory-rollback CONFIRM");
    n = 0; line[0] = 0;
}

/* ------------------------------------------------------------------ boot and loop */
int app_boot(void)
{
    hal_init();
    log_s("MRV308_Rebuild MCU " FW_VERSION_STR);
    hal_wdt_start();

    jobs_journal_mount();                                 /* boot ID = journal sequence */
    if (config_load(&cfg) == 1) log_s("config: first boot, MAC derived from UID and stored");
    (void)cal_load(&cal);
    store_scan();                                         /* MON-10: JEDEC, record copies, web image CRC (~45 KiB read) */

    phy_reset_pulse();
    if (boot_fpga()) {
        /* docs/02 §4 step 11: no automatic fallback to a factory FPGA image (it expects the
         * factory MCU protocol). Stay alive on the service console. */
        log_s("boot: no bootable FPGA image; service console only");
        return -1;
    }
    (void)phy_init();
    telemetry_init();
    fpga_net_config();
    jobs_init(jobs_boot_id(), &ntp);
    http_init(&cfg, &cal, &ntp);
    t_link = t_tele = hal_ms() - 1000u;                   /* link and telemetry on the first pass */
    return 0;
}

void app_step(void)
{
    uint32_t now = hal_ms();
    (void)fpga_events();                                  /* read-and-clear sticky event bits */
    netif_poll(st);
    http_poll(st);
    jobs_poll(st);
    ntp_service();
    if (now - t_link >= 250u) { t_link = now; link_poll(); }
    if (now - t_tele >= 1000u) { t_tele = now; telemetry_poll_1s(); confirm_trial(); }
    console_poll();
    hal_wdt_kick();
    hal_idle();                                           /* WFI until the next SysTick */
}

void app_console_step(void) { console_poll(); hal_wdt_kick(); hal_idle(); }

#ifndef APP_NO_MAIN
int main(void)
{
    if (app_boot()) for (;;) app_console_step();
    for (;;) app_step();
}
#endif
