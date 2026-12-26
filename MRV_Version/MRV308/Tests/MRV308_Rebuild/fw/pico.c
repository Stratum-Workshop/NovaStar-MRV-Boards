/* MRV308_Rebuild - Pico heartbeat parser (MON-04). Format and rules in pico.h. */
#include "pico.h"
#include <string.h>

pico_t pico;

void pico_reset(void) { memset(&pico, 0, sizeof pico); }

/* decimal field of 1..10 digits that fits 32 bits; advances *p past it and one space */
static int dec(const char **p, uint32_t *v)
{
    const char *s = *p; uint64_t x = 0; unsigned n = 0;
    while (*s >= '0' && *s <= '9') { x = x * 10u + (uint64_t)(*s - '0'); s++; if (++n > 10 || x > 0xFFFFFFFFull) return -1; }
    if (!n || *s != ' ') return -1;
    *v = (uint32_t)x; *p = s + 1;
    return 0;
}
static int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

int pico_line(const char *line, uint32_t now_ms)
{
    const char *p, *star;
    char ver[16]; unsigned n = 0, sum = 0;
    uint32_t clk, usb, act, ram;
    if (strncmp(line, "@pico ", 6) != 0) return 0;
    star = strchr(line, '*');
    /* checksum: "*xx" ends the line, preceded by a space; sum of everything before that space */
    if (!star || star == line || star[-1] != ' ' || hex(star[1]) < 0 || hex(star[2]) < 0 || star[3]) goto bad;
    for (p = line; p < star - 1; p++) sum += (unsigned char)*p;
    if ((sum & 0xFFu) != (unsigned)(hex(star[1]) * 16 + hex(star[2]))) goto bad;
    p = line + 6;
    while (*p > ' ' && *p < 0x7F && *p != '*') { if (n + 1 >= sizeof ver) goto bad; ver[n++] = *p++; }
    ver[n] = 0;
    if (!n || *p != ' ') goto bad;
    p++;
    if (dec(&p, &clk) || dec(&p, &usb) || usb > 1u || dec(&p, &act) || dec(&p, &ram) || p != star) goto bad;
    memcpy(pico.ver, ver, n + 1);
    pico.clk_hz = clk; pico.usb = (uint8_t)usb; pico.activity = act; pico.ram_free = ram;
    pico.at_ms = now_ms; pico.seen = 1; pico.ok++;
    return 1;
bad:
    pico.bad++;
    return 1;
}

int pico_present(uint32_t now_ms) { return pico.seen && (uint32_t)(now_ms - pico.at_ms) < PICO_STALE_MS; }
