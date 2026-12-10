/* zerobrowser - keyboard web browser for the M5 CardputerZero (320x170). */
#ifndef ZB_H
#define ZB_H
#include <stdint.h>
#include <stddef.h>

#define ZB_VERSION "0.1.10"

/* ---- fonts (fonts.c, shared with zeroterm) ---- */
struct font {
    const char *name;
    uint8_t w, h;
    uint16_t n;
    const uint16_t *cp;
    const uint8_t *bm;
};
extern const struct font zt_fonts[];
extern const int zt_nfonts;
int zt_wide(uint32_t cp);

/* ---- framebuffer (fb.c) ---- */
extern int fb_w, fb_h;
int fb_open(const char *path);
void fb_fill(int x, int y, int w, int h, uint16_t c);
int fb_glyph(const struct font *f, int x, int y, uint32_t ch, uint16_t fg, uint16_t bg);
int fb_text(const struct font *f, int x, int y, const char *utf8, uint16_t fg, uint16_t bg);
/* like fb_text but clipped at xmax; bg TRANSPARENT draws only the glyph */
int fb_textn(const struct font *f, int x, int y, int xmax, const char *utf8, uint16_t fg, uint16_t bg);
void fb_blit(int x, int y, int w, int h, const uint16_t *src, int sstride);
void fb_blend(int x, int y, int w, int h, uint16_t c);     /* 50% darken toward c */
uint16_t rgb565(int r, int g, int b);
void fb_flush(int y0, int y1);
void fb_pixel(int x, int y, uint16_t c);
int fb_icon(int x, int y, char id, uint16_t c, int scale);  /* 7x7 icon times scale */
int fb_keybar(int x, int y, int xmax, const char *spec, uint16_t bg);  /* "KEY:label KEY:@icon" */
uint16_t *fb_back(void);
int text_width(const struct font *f, const char *s);
#define TRANSPARENT 0x0001
int utf8_len(const char *s);                               /* code points */
const char *utf8_next(const char *s, uint32_t *cp);

/* ---- keyboard (input.c, shared with zeroterm) ---- */
enum {
    K_NONE = 0, K_UP = 0x10000, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_PGUP, K_PGDN,
    K_INS, K_DEL, K_F1, K_F12 = K_F1 + 11, K_HELP, K_SHOT, K_BRUP, K_BRDN, K_VOLUP, K_VOLDN, K_MUTE,
    K_VNOFF, K_VNTELEX, K_VNVNI    /* vnimed state changes */
};
enum { M_SHIFT = 1, M_CTRL = 2, M_ALT = 4 };
struct keyev { int key; int mods; };
void input_init(const char *extra);
int input_fds(int *fds, int max);
int input_read(int fd, struct keyev *out, int max);
int input_repeat_due(void);
int input_repeat(struct keyev *out);
void input_rescan(void);
int input_sticky(void);
int input_vnimed(void);                 /* the system-wide input method (vnimed) is running */

/* ---- tiny JSON (json.c) ---- */
const char *js_skip(const char *p);
const char *js_get(const char *obj, const char *path);     /* "a.b.c", NULL if absent */
int js_str(const char *v, char *out, int n);                /* decoded length, -1 if not a string */
double js_num(const char *v, double def);
int js_bool(const char *v);
const char *js_arr_first(const char *arr);                  /* first element or NULL */
const char *js_arr_next(const char *elem);                  /* next element or NULL */
/* append s as a JSON string literal (with quotes) to buf; returns new length */
int js_esc(char *buf, int len, int cap, const char *s);

/* ---- images (img.c) ---- */
/* decode base64 PNG/JPEG into an RGB565 buffer of dw x dh (stride dw); returns 0 ok */
int img_decode_b64(const char *b64, int b64len, uint16_t *dst, int dw, int dh, int *ow, int *oh);
int img_have_jpeg(void);

/* ---- chromium devtools over a pipe (cdp.c) ---- */
typedef void (*cdp_cb)(const char *msg, long ctx);
int cdp_start(const char *profile, int vw, int vh);
int cdp_fd(void);
int cdp_pid(void);
/* returns message id; fmt is the params object body without braces (may be "") */
int cdp_call(const char *session, cdp_cb cb, long ctx, const char *method, const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));
/* reads available data and dispatches; returns -1 when chromium is gone */
int cdp_pump(void (*on_event)(const char *method, const char *msg, const char *session));
void cdp_stop(void);
void cdp_kill(void);

/* ---- video player (video.c) ---- */
int video_open(const char *page_url, const char *direct_url, const char *title);
int video_active(void);
int video_fds(int *fds, short *ev, int max);
void video_handle(int fd);
int video_key(struct keyev k);      /* 1 if consumed */
int video_timeout(void);            /* ms until the player wants a tick */
void video_tick(void);
void video_close(void);
int video_is_url(const char *url);
int video_available(void);

/* ---- clipboard (clip.c, shared with zeroterm) ---- */
#define CLIP_MAX (256 * 1024)
#define CLIP_KEEP 30
int clip_add(const char *data, int len);            /* new current entry */
char *clip_get(int id, int *len);                   /* id 0 = current; malloc'd */
int clip_list(int *ids, int max);                   /* newest first */
int clip_del(int id);
int clip_use(int id);                               /* promote to current */

/* ---- QR (qr.c) ---- */
int qr_encode(const char *text, uint8_t **m);       /* returns width, 0 on failure */

/* ---- web clipboard server (http.c) ---- */
extern int http_port;
extern char http_token[12];
extern long http_last_ms;
int http_start(int port);
void http_stop(void);
int http_running(void);
int http_url(char *buf, int n);                     /* 0 when there is no network */
int http_fds(int *fds, short *events, int max);
void http_handle(int fd, short revents);
void http_type(const char *s, int n);               /* main.c: type into the page */
/* main.c: files uploaded from the phone; 1 attached to the page's file input,
 * 2 dropped onto the page, 0 only saved */
int http_files(int drop, const char *const *paths, int n);
int http_chooser(void);                             /* main.c: a page waits for a file */

/* ---- shared helpers (main.c) ---- */
long now_ms(void);
void ui_toast(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ui_redraw_all(void);
const char *zb_cfgdir(void);
const char *zb_datadir(void);
const char *zb_dldir(void);                         /* ~/Downloads */
extern const struct font *F_SM, *F_MD, *F_TINY;

/* palette */
#define C_BG      0x0000
#define C_BAR     0x18E3
#define C_FG      0xFFFF
#define C_DIM     0x8410
#define C_ACC     0x05FF
#define C_YEL     0xFFE0
#define C_RED     0xF800
#define C_GRN     0x07E0
#define C_SEL     0x2A7F
#endif
