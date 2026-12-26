/* MRV308_Rebuild - tiny JSON writer (no printf; 64 KiB Flash part). */
#ifndef JSONW_H
#define JSONW_H
#include <stdint.h>
#include <stddef.h>

typedef struct { char *p; size_t n, cap; uint8_t bad, first; } jw_t;

void jw_init(jw_t *w, char *buf, size_t cap);
void jw_raw(jw_t *w, const char *s);
void jw_ch(jw_t *w, char c);
void jw_str(jw_t *w, const char *s);                 /* quoted, escaped */
void jw_u64(jw_t *w, uint64_t v);
void jw_i64(jw_t *w, int64_t v);
void jw_fix(jw_t *w, int64_t v, unsigned decimals);  /* v / 10^decimals */
void jw_ip(jw_t *w, uint32_t ip);                     /* "a.b.c.d" quoted */
void jw_hex32(jw_t *w, uint32_t v);                   /* "0x01234567" quoted */
void jw_obj(jw_t *w);                                 /* { */
void jw_end(jw_t *w);                                 /* } */
void jw_arr(jw_t *w);                                 /* [ */
void jw_arr_end(jw_t *w);                             /* ] */
void jw_key(jw_t *w, const char *k);                  /* "k": with comma handling */
void jw_sep(jw_t *w);                                 /* comma for array items */

/* WEB-05 / MON-09 metric object: {"v":..,"u":..,"raw":..,"t":..,"src":..,"avg":..,"cal":..,"q":..}
 * q in "ok","uncal","est","stale","fault","na". For "fault"/"na", v is null and why is set. */
typedef struct {
    int64_t     v;  uint8_t dec;     /* value = v / 10^dec */
    const char *u, *src, *cal, *q, *why;
    int32_t     raw;                 /* < 0 = omit */
    uint64_t    t;                   /* board monotonic us */
    uint16_t    avg;                 /* samples averaged, 0 = omit */
} metric_t;
void jw_metric(jw_t *w, const char *key, const metric_t *m);
void jw_na(jw_t *w, const char *key, const char *unit, const char *why);

#endif
