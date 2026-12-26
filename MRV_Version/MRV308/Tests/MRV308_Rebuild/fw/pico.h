/* MRV308_Rebuild - Pico service interface status (MON-04).
 *
 * The Pico is not part of the product. When it is attached to J6 (its GP2 drives the GD32
 * USART0 RX, PA10), its firmware sends a heartbeat line on the service console every 2 s:
 *
 *   @pico <version> <clk_hz> <usb> <activity> <ram_free> *<xx>
 *
 * version   1..15 printable characters, no spaces (e.g. writer-1.1)
 * clk_hz    configured Pico system clock, decimal
 * usb       1 = USB enumerated by a host, 0 = not
 * activity  instrumented operations since the Pico started (SWD/Flash transactions), decimal
 * ram_free  free Pico RAM in bytes, decimal
 * xx        two hex digits: the 8-bit sum of every character before the space ahead of '*'
 *
 * A line that fails any check is counted and ignored. Without a valid line for 6 s the Pico is
 * reported "na": its absence changes nothing else. Its figures are shown as the Pico's own,
 * never as an MRV308 rail or temperature. */
#ifndef PICO_H
#define PICO_H
#include <stdint.h>

#define PICO_STALE_MS 6000u

typedef struct {
    uint8_t  seen;              /* at least one valid line since boot */
    uint32_t at_ms;             /* hal_ms() of the last valid line */
    char     ver[16];
    uint32_t clk_hz, activity, ram_free;
    uint8_t  usb;
    uint32_t ok, bad;           /* lines accepted / rejected */
} pico_t;

extern pico_t pico;

int  pico_line(const char *line, uint32_t now_ms);   /* 1 if it was a heartbeat line (valid or not) */
int  pico_present(uint32_t now_ms);
void pico_reset(void);

#endif
