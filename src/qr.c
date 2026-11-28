/* QR codes via libqrencode, loaded only while the QR window is being drawn. */
#include <dlfcn.h>
#include <stdlib.h>
#include "zb.h"

typedef struct { int version; int width; unsigned char *data; } QRcode;

int qr_encode(const char *text, uint8_t **m)
{
    int n = 0;
    void *h = dlopen("libqrencode.so.4", RTLD_NOW);
    if (!h) return 0;
    QRcode *(*enc)(const char *, int, int) = (QRcode *(*)(const char *, int, int))dlsym(h, "QRcode_encodeString8bit");
    void (*fr)(QRcode *) = (void (*)(QRcode *))dlsym(h, "QRcode_free");
    QRcode *q = enc && fr ? enc(text, 0, 0 /* QR_ECLEVEL_L */) : NULL;
    if (q) {
        n = q->width;
        *m = malloc((size_t)n * n);
        if (*m) for (int i = 0; i < n * n; i++) (*m)[i] = q->data[i] & 1;
        else n = 0;
        fr(q);
    }
    dlclose(h);
    return n;
}
