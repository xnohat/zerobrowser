/* Just enough JSON to read Chromium DevTools messages in place (no allocation). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zb.h"

static const char *ws(const char *p)
{
    while (p && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
    return p;
}

static const char *skip_str(const char *p)     /* p at opening quote */
{
    for (p++; *p && *p != '"'; p++)
        if (*p == '\\' && p[1]) p++;
    return *p ? p + 1 : p;
}

/* p at the start of a value; returns the first char after it */
const char *js_skip(const char *p)
{
    p = ws(p);
    if (!p || !*p) return p;
    if (*p == '"') return skip_str(p);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        for (; *p; p++) {
            if (*p == '"') { p = skip_str(p) - 1; continue; }
            if (*p == '{' || *p == '[') depth++;
            else if (*p == '}' || *p == ']') { if (--depth == 0) return p + 1; }
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n') p++;
    return p;
}

static const char *member(const char *obj, const char *key, int klen)
{
    const char *p = ws(obj);
    if (!p || *p != '{') return NULL;
    p = ws(p + 1);
    while (*p == '"') {
        const char *k = p + 1, *e = skip_str(p);
        int match = (e - k - 1) == klen && !memcmp(k, key, klen);
        p = ws(e);
        if (*p != ':') return NULL;
        p = ws(p + 1);
        if (match) return p;
        p = ws(js_skip(p));
        if (*p == ',') p = ws(p + 1);
    }
    return NULL;
}

const char *js_get(const char *obj, const char *path)
{
    const char *p = obj;
    while (p && *path) {
        const char *dot = strchr(path, '.');
        int n = dot ? (int)(dot - path) : (int)strlen(path);
        p = member(p, path, n);
        path += n + (dot ? 1 : 0);
    }
    return p;
}

static int hex4(const char *p)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        int c = p[i], d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                        : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v << 4 | d;
    }
    return v;
}

static int put8(char *o, int n, int len, unsigned cp)
{
    char b[4]; int k;
    if (cp < 0x80) { b[0] = cp; k = 1; }
    else if (cp < 0x800) { b[0] = 0xC0 | cp >> 6; b[1] = 0x80 | (cp & 63); k = 2; }
    else if (cp < 0x10000) { b[0] = 0xE0 | cp >> 12; b[1] = 0x80 | (cp >> 6 & 63); b[2] = 0x80 | (cp & 63); k = 3; }
    else { b[0] = 0xF0 | cp >> 18; b[1] = 0x80 | (cp >> 12 & 63); b[2] = 0x80 | (cp >> 6 & 63); b[3] = 0x80 | (cp & 63); k = 4; }
    if (len + k < n) memcpy(o + len, b, k);
    return len + k;
}

int js_str(const char *v, char *out, int n)
{
    int len = 0;
    if (n > 0) out[0] = 0;
    v = ws(v);
    if (!v || *v != '"') return -1;
    for (v++; *v && *v != '"'; v++) {
        unsigned c = (unsigned char)*v;
        if (c == '\\') {
            v++;
            switch (*v) {
            case 'n': c = '\n'; break; case 't': c = '\t'; break; case 'r': c = '\r'; break;
            case 'b': c = '\b'; break; case 'f': c = '\f'; break;
            case 'u': {
                int h = hex4(v + 1);
                if (h < 0) { c = '?'; break; }
                v += 4; c = h;
                if (c >= 0xD800 && c < 0xDC00 && v[1] == '\\' && v[2] == 'u') {
                    int l = hex4(v + 3);
                    if (l >= 0xDC00 && l < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (l - 0xDC00); v += 6; }
                }
                len = put8(out, n, len, c);
                continue;
            }
            case 0: v--; continue;
            default: c = (unsigned char)*v;
            }
        }
        if (len + 1 < n) out[len] = c;
        len++;
    }
    if (n > 0) out[len < n ? len : n - 1] = 0;
    return len;
}

double js_num(const char *v, double def)
{
    v = ws(v);
    if (!v || !*v || *v == 'n' || *v == '"' || *v == '{' || *v == '[') return def;
    if (*v == 't') return 1;
    if (*v == 'f') return 0;
    return strtod(v, NULL);
}

int js_bool(const char *v) { v = ws(v); return v && *v == 't'; }

const char *js_arr_first(const char *arr)
{
    arr = ws(arr);
    if (!arr || *arr != '[') return NULL;
    arr = ws(arr + 1);
    return *arr == ']' || !*arr ? NULL : arr;
}

const char *js_arr_next(const char *e)
{
    e = ws(js_skip(e));
    if (*e != ',') return NULL;
    return ws(e + 1);
}

int js_esc(char *buf, int len, int cap, const char *s)
{
#define PUT(c) do { if (len + 1 < cap) buf[len] = (c); len++; } while (0)
    PUT('"');
    for (; *s; s++) {
        unsigned char c = *s;
        if (c == '"' || c == '\\') { PUT('\\'); PUT(c); }
        else if (c == '\n') { PUT('\\'); PUT('n'); }
        else if (c == '\r') { PUT('\\'); PUT('r'); }
        else if (c == '\t') { PUT('\\'); PUT('t'); }
        else if (c < 0x20) { char h[8]; snprintf(h, sizeof h, "\\u%04x", c); for (char *q = h; *q; q++) PUT(*q); }
        else PUT(c);
    }
    PUT('"');
    if (cap > 0) buf[len < cap ? len : cap - 1] = 0;
    return len;
#undef PUT
}
