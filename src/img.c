/* Screencast frame decoding: base64 JPEG -> RGB565 via libturbojpeg (dlopen'd,
 * so no -dev package is needed to build). */
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include "zb.h"

typedef void *tjhandle;
static tjhandle (*tjInit)(void);
static int (*tjHeader)(tjhandle, const unsigned char *, unsigned long, int *, int *, int *, int *);
static int (*tjDecomp)(tjhandle, const unsigned char *, unsigned long, unsigned char *, int, int, int, int, int);
static tjhandle tj;
static int tried;
static unsigned char *bin, *rgb;
static size_t bincap, rgbcap;

int img_have_jpeg(void)
{
    if (!tried) {
        tried = 1;
        void *h = dlopen("libturbojpeg.so.0", RTLD_NOW);
        if (h) {
            tjInit = (tjhandle (*)(void))dlsym(h, "tjInitDecompress");
            tjHeader = (int (*)(tjhandle, const unsigned char *, unsigned long, int *, int *, int *, int *))
                       dlsym(h, "tjDecompressHeader3");
            tjDecomp = (int (*)(tjhandle, const unsigned char *, unsigned long, unsigned char *, int, int, int, int, int))
                       dlsym(h, "tjDecompress2");
            if (tjInit && tjHeader && tjDecomp) tj = tjInit();
        }
    }
    return tj != NULL;
}

static int b64v(int c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 :
           c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
}

int img_decode_b64(const char *s, int n, uint16_t *dst, int dw, int dh, int *ow, int *oh)
{
    if (!img_have_jpeg()) return -1;
    if ((size_t)n > bincap) { free(bin); bincap = n; bin = malloc(bincap); if (!bin) { bincap = 0; return -1; } }
    size_t len = 0; unsigned acc = 0; int bits = 0;
    for (int i = 0; i < n; i++) {
        int v = b64v((unsigned char)s[i]);
        if (v < 0) continue;
        acc = acc << 6 | v; bits += 6;
        if (bits >= 8) { bits -= 8; bin[len++] = acc >> bits & 0xFF; }
    }
    int w, h, ss, cs;
    if (tjHeader(tj, bin, len, &w, &h, &ss, &cs)) return -1;
    if ((size_t)w * h * 3 > rgbcap) { free(rgb); rgbcap = (size_t)w * h * 3; rgb = malloc(rgbcap); if (!rgb) { rgbcap = 0; return -1; } }
    /* pixel format 0 = TJPF_RGB; flags: FASTUPSAMPLE | FASTDCT */
    if (tjDecomp(tj, bin, len, rgb, w, w * 3, h, 0, 256 | 2048)) return -1;
    /* fit into dw x dh with nearest-neighbour when the frame is bigger */
    int tw = w, th = h;
    if (tw > dw) { th = th * dw / tw; tw = dw; }
    if (th > dh) { tw = tw * dh / th; th = dh; }
    for (int y = 0; y < th; y++) {
        const unsigned char *row = rgb + (size_t)(y * h / th) * w * 3;
        uint16_t *o = dst + (size_t)y * dw;
        if (tw == w)
            for (int x = 0; x < tw; x++, row += 3) o[x] = (row[0] >> 3) << 11 | (row[1] >> 2) << 5 | row[2] >> 3;
        else
            for (int x = 0; x < tw; x++) {
                const unsigned char *p = row + (size_t)(x * w / tw) * 3;
                o[x] = (p[0] >> 3) << 11 | (p[1] >> 2) << 5 | p[2] >> 3;
            }
    }
    *ow = tw; *oh = th;
    /* frames are small; drop the decode buffers if one huge frame came by */
    if (rgbcap > 600000) { free(rgb); rgb = NULL; rgbcap = 0; }
    if (bincap > 400000) { free(bin); bin = NULL; bincap = 0; }
    return 0;
}
