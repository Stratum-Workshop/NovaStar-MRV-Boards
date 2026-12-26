/* MRV308_Rebuild - tiny JSON writer. STATUS: written offline, not compiled. */
#include "jsonw.h"
#include <string.h>

void jw_init(jw_t *w, char *buf, size_t cap) { w->p = buf; w->n = 0; w->cap = cap; w->bad = 0; w->first = 1; if (cap) buf[0] = 0; }

void jw_ch(jw_t *w, char c)
{
    if (w->n + 1 >= w->cap) { w->bad = 1; return; }
    w->p[w->n++] = c; w->p[w->n] = 0;
}
void jw_raw(jw_t *w, const char *s) { while (*s) jw_ch(w, *s++); }

void jw_str(jw_t *w, const char *s)
{
    jw_ch(w, '"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { jw_ch(w, '\\'); jw_ch(w, (char)c); }
        else if (c < 0x20) jw_ch(w, '?');            /* never emit raw control characters */
        else jw_ch(w, (char)c);
    }
    jw_ch(w, '"');
}

void jw_u64(jw_t *w, uint64_t v)
{
    char t[21]; int i = 20; t[i] = 0;
    do { t[--i] = (char)('0' + (v % 10u)); v /= 10u; } while (v);
    jw_raw(w, &t[i]);
}
void jw_i64(jw_t *w, int64_t v) { if (v < 0) { jw_ch(w, '-'); jw_u64(w, (uint64_t)(-v)); } else jw_u64(w, (uint64_t)v); }

void jw_fix(jw_t *w, int64_t v, unsigned dec)
{
    uint64_t p = 1, a; unsigned i;
    for (i = 0; i < dec; i++) p *= 10u;
    if (v < 0) { jw_ch(w, '-'); a = (uint64_t)(-v); } else a = (uint64_t)v;
    jw_u64(w, a / p);
    if (dec) {
        uint64_t f = a % p; char t[20];
        jw_ch(w, '.');
        for (i = dec; i > 0; i--) { t[i - 1] = (char)('0' + f % 10u); f /= 10u; }
        t[dec] = 0; jw_raw(w, t);
    }
}

void jw_ip(jw_t *w, uint32_t ip)
{
    jw_ch(w, '"');
    jw_u64(w, ip >> 24); jw_ch(w, '.'); jw_u64(w, (ip >> 16) & 255u); jw_ch(w, '.');
    jw_u64(w, (ip >> 8) & 255u); jw_ch(w, '.'); jw_u64(w, ip & 255u);
    jw_ch(w, '"');
}
void jw_hex32(jw_t *w, uint32_t v)
{
    static const char hx[] = "0123456789abcdef"; int i;
    jw_raw(w, "\"0x");
    for (i = 28; i >= 0; i -= 4) jw_ch(w, hx[(v >> i) & 15u]);
    jw_ch(w, '"');
}

void jw_obj(jw_t *w) { jw_ch(w, '{'); w->first = 1; }
void jw_end(jw_t *w) { jw_ch(w, '}'); w->first = 0; }
void jw_arr(jw_t *w) { jw_ch(w, '['); w->first = 1; }
void jw_arr_end(jw_t *w) { jw_ch(w, ']'); w->first = 0; }
/* `first`: nothing written yet at the current level. A member counts as written once its key
 * is out, so the next key gets its comma whatever the value was; jw_key must not set first
 * again, or every scalar value loses its comma ({"t":1"now":2}). A nested object or array
 * value sets first itself, and jw_end / jw_arr_end clear it. Tested by fw/test/test_http.c H1. */
void jw_sep(jw_t *w) { if (!w->first) jw_ch(w, ','); w->first = 0; }
void jw_key(jw_t *w, const char *k) { jw_sep(w); jw_str(w, k); jw_ch(w, ':'); }

void jw_metric(jw_t *w, const char *key, const metric_t *m)
{
    int nullv = m->q && (!strcmp(m->q, "fault") || !strcmp(m->q, "na"));
    jw_key(w, key); jw_obj(w);
    jw_key(w, "v"); if (nullv) jw_raw(w, "null"); else jw_fix(w, m->v, m->dec);
    if (m->u)   { jw_key(w, "u");   jw_str(w, m->u); }
    if (m->raw >= 0) { jw_key(w, "raw"); jw_i64(w, m->raw); }
    jw_key(w, "t"); jw_u64(w, m->t);
    if (m->src) { jw_key(w, "src"); jw_str(w, m->src); }
    if (m->avg) { jw_key(w, "avg"); jw_u64(w, m->avg); }
    if (m->cal) { jw_key(w, "cal"); jw_str(w, m->cal); }
    jw_key(w, "q"); jw_str(w, m->q ? m->q : "ok");
    if (m->why) { jw_key(w, "why"); jw_str(w, m->why); }
    jw_end(w);
}

void jw_na(jw_t *w, const char *key, const char *unit, const char *why)
{
    jw_key(w, key); jw_obj(w);
    jw_key(w, "v"); jw_raw(w, "null");
    if (unit) { jw_key(w, "u"); jw_str(w, unit); }
    jw_key(w, "q"); jw_str(w, "na");
    jw_key(w, "why"); jw_str(w, why);
    jw_end(w);
}
