/* zerobrowser - a keyboard-driven web browser for the M5 CardputerZero.
 *
 * The page engine is chromium-headless-shell, driven over a DevTools pipe.
 * This process owns the 320x170 framebuffer and the keyboard: it shows the
 * page's screencast, draws a mouse cursor moved with the keys, link hints,
 * the URL bar, tabs and menus. Only the active tab (plus a few recently used
 * ones) keeps a live renderer; the others are stored as URLs. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "zb.h"
#include "vnime.h"

const struct font *F_SM, *F_MD, *F_TINY;

/* ------------------------------------------------------------------ utils */
long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000;
}

static char cfgdir[512], datadir[512];
const char *zb_cfgdir(void) { return cfgdir; }
const char *zb_datadir(void) { return datadir; }

static void mkdirs(const char *p)
{
    char b[512];
    snprintf(b, sizeof b, "%s", p);
    for (char *s = b + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(b, 0700); *s = '/'; }
    mkdir(b, 0700);
}

static char *xstrdup(const char *s) { char *r = strdup(s ? s : ""); if (!r) abort(); return r; }

static int ci_contains(const char *hay, const char *needle)
{
    if (!*needle) return 1;
    for (; *hay; hay++) {
        int i = 0;
        while (needle[i] && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (!needle[i]) return 1;
    }
    return 0;
}

static void host_of(const char *url, char *out, int n)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    if (!strncmp(p, "www.", 4)) p += 4;
    int i = 0;
    while (p[i] && p[i] != '/' && p[i] != '?' && p[i] != '#' && i < n - 1) { out[i] = p[i]; i++; }
    out[i] = 0;
}

static int mem_avail_mb(void)
{
    char line[128];
    int mb = -1;
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return -1;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "MemAvailable:", 13)) { mb = atoi(line + 13) / 1024; break; }
    fclose(f);
    return mb;
}

/* ------------------------------------------------------------------ state */
enum { MODE_NAV, MODE_INSERT, MODE_HINT, MODE_URL, MODE_LIST, MODE_FIND, MODE_DIALOG, MODE_SELECT, MODE_QR, MODE_DRAG };
static int mode = MODE_NAV;

#define MAXTABS 24
struct tab {
    int uid;
    char tid[48], sess[48];
    char url[2048], title[256];
    int live, attaching, loading, crashed;
    char pending[2048];         /* navigation requested while the target was still attaching */
    long used;
    int desktop, nojs;
    int scroll, want_scroll;
};
static struct tab tabs[MAXTABS];
static int ntabs, cur = -1, next_uid = 1, pending_creates;
static char closed_urls[8][2048];
static int nclosed;

/* settings */
#define ZOOM_DEFAULT 3
static int zoom_i = ZOOM_DEFAULT;
static const int zoom_w[] = {240, 280, 320, 360, 412, 480, 600, 800, 980, 1280};
#define NZOOM (int)(sizeof zoom_w / sizeof zoom_w[0])
static int fullscreen, max_live = 1, auto_video = 1, keybar = 1;
static struct vnime ime = { .method = VN_TELEX };     /* Vietnamese input */
static int ime_on;
static int ext_ime;          /* vnimed state: 0 off, 1 Telex, 2 VNI */

static void ext_ime_load(void)
{
    char b[16] = "";
    FILE *f = fopen("/run/vnimed.state", "r");
    ext_ime = 0;
    if (!f) return;
    if (fgets(b, sizeof b, f)) ext_ime = !strncmp(b, "telex", 5) ? 1 : !strncmp(b, "vni", 3) ? 2 : 0;
    fclose(f);
}
static char home_url[1024] = "";
static char search_url[512] = "https://www.bing.com/search?q=";

static int bar_h(void) { return fullscreen ? 0 : 12; }
static int page_y(void) { return bar_h(); }
static int kb_h(void) { return fullscreen || !keybar ? 0 : 11; }   /* key-hint bar at the bottom */
static int page_h(void) { return fb_h - bar_h() - kb_h(); }
static int css_w(void) { struct tab *t = cur >= 0 ? &tabs[cur] : NULL; return t && t->desktop ? zoom_w[NZOOM - 2 > zoom_i + 4 ? zoom_i + 4 : NZOOM - 2] : zoom_w[zoom_i]; }
static double scale(void) { return (double)fb_w / css_w(); }       /* screen px per CSS px */

static uint16_t *pagebuf;
static int page_have;                   /* a frame for the current tab is in pagebuf */
static int cx = 160, cy = 80;           /* cursor, screen coordinates */
static int dirty = 1, quit;
static long last_render, last_move_sent;
static int move_pending;
static char toast_msg[160];
static long toast_until;
static int memmb = -1;
static char dldir[600];
const char *zb_dldir(void) { return dldir; }
static long next_status;

/* ------------------------------------------------------------------ toast */
void ui_toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(toast_msg, sizeof toast_msg, fmt, ap);
    va_end(ap);
    toast_until = now_ms() + 2500;
    dirty = 1;
}
void ui_redraw_all(void) { dirty = 1; page_have = page_have; }

/* ------------------------------------------------------------------ files */
#define HISTMAX 400
static char *hist_url[HISTMAX], *hist_title[HISTMAX];
static int nhist;
#define BMMAX 200
static char *bm_url[BMMAX], *bm_title[BMMAX];
static int nbm;

static void path_join(char *out, int n, const char *dir, const char *name) { snprintf(out, n, "%s/%s", dir, name); }

static void hist_mem_add(const char *url, const char *title)
{
    for (int i = 0; i < nhist; i++)
        if (!strcmp(hist_url[i], url)) {        /* move to newest */
            char *u = hist_url[i], *t = hist_title[i];
            memmove(hist_url + i, hist_url + i + 1, (nhist - i - 1) * sizeof(char *));
            memmove(hist_title + i, hist_title + i + 1, (nhist - i - 1) * sizeof(char *));
            hist_url[nhist - 1] = u; hist_title[nhist - 1] = t;
            if (title && *title) { free(t); hist_title[nhist - 1] = xstrdup(title); }
            return;
        }
    if (nhist == HISTMAX) {
        free(hist_url[0]); free(hist_title[0]);
        memmove(hist_url, hist_url + 1, (HISTMAX - 1) * sizeof(char *));
        memmove(hist_title, hist_title + 1, (HISTMAX - 1) * sizeof(char *));
        nhist--;
    }
    hist_url[nhist] = xstrdup(url); hist_title[nhist] = xstrdup(title); nhist++;
}

static void history_load(void)
{
    char p[600], line[2400];
    path_join(p, sizeof p, datadir, "history");
    FILE *f = fopen(p, "r");
    if (!f) return;
    int lines = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        char *tab = strchr(line, '\t');
        if (tab) *tab++ = 0;
        if (*line) hist_mem_add(line, tab ? tab : "");
        lines++;
    }
    fclose(f);
    if (lines > 3 * HISTMAX) {          /* compact */
        f = fopen(p, "w");
        if (f) { for (int i = 0; i < nhist; i++) fprintf(f, "%s\t%s\n", hist_url[i], hist_title[i]); fclose(f); }
    }
}

static int skip_history(const char *url) { return !*url || !strncmp(url, "about:", 6) || !strncmp(url, "data:", 5) || !strncmp(url, "chrome", 6); }

static void history_add(const char *url, const char *title)
{
    if (skip_history(url)) return;
    hist_mem_add(url, title);
    char p[600];
    path_join(p, sizeof p, datadir, "history");
    FILE *f = fopen(p, "a");
    if (f) { fprintf(f, "%s\t%s\n", url, title); fclose(f); }
}

static void bm_save(void)
{
    char p[600];
    path_join(p, sizeof p, cfgdir, "bookmarks");
    FILE *f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < nbm; i++) fprintf(f, "%s\t%s\n", bm_url[i], bm_title[i]);
    fclose(f);
}

static void bm_load(void)
{
    char p[600], line[2400];
    path_join(p, sizeof p, cfgdir, "bookmarks");
    FILE *f = fopen(p, "r");
    if (!f) {
        static const char *const def[][2] = {
            {"https://www.google.com", "Google"}, {"https://m.youtube.com", "YouTube"},
            {"https://en.m.wikipedia.org", "Wikipedia"}, {"https://news.ycombinator.com", "Hacker News"},
            {"https://lite.duckduckgo.com/lite/", "DuckDuckGo Lite"}, {"https://vnexpress.net", "VnExpress"},
            {"https://github.com", "GitHub"},
        };
        for (unsigned i = 0; i < sizeof def / sizeof def[0]; i++) {
            bm_url[nbm] = xstrdup(def[i][0]); bm_title[nbm] = xstrdup(def[i][1]); nbm++;
        }
        return;
    }
    while (nbm < BMMAX && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        char *tab = strchr(line, '\t');
        if (tab) *tab++ = 0;
        if (!*line) continue;
        bm_url[nbm] = xstrdup(line); bm_title[nbm] = xstrdup(tab ? tab : ""); nbm++;
    }
    fclose(f);
}

static void settings_save(void)
{
    char p[600];
    path_join(p, sizeof p, cfgdir, "settings");
    FILE *f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "zoom=%d\nfullscreen=%d\nmax_live=%d\nauto_video=%d\nkeybar=%d\nhome=%s\nsearch=%s\nime=%s\nvn=%d\n", zoom_i, fullscreen, max_live, auto_video, keybar, home_url, search_url,
            ime.method == VN_VNI ? "vni" : "telex", ime_on);
    fclose(f);
}

static void settings_load(void)
{
    char p[600], line[1200];
    path_join(p, sizeof p, cfgdir, "settings");
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "zoom")) { zoom_i = atoi(v); if (zoom_i < 0 || zoom_i >= NZOOM) zoom_i = ZOOM_DEFAULT; }
        else if (!strcmp(line, "fullscreen")) fullscreen = atoi(v);
        else if (!strcmp(line, "max_live")) { max_live = atoi(v); if (max_live < 1) max_live = 1; if (max_live > 6) max_live = 6; }
        else if (!strcmp(line, "auto_video")) auto_video = atoi(v);
        else if (!strcmp(line, "keybar")) keybar = atoi(v);
        else if (!strcmp(line, "ime")) ime.method = strcmp(v, "vni") ? VN_TELEX : VN_VNI;
        else if (!strcmp(line, "vn")) ime_on = atoi(v) != 0;
        else if (!strcmp(line, "home")) snprintf(home_url, sizeof home_url, "%s", v);
        else if (!strcmp(line, "search") && *v) snprintf(search_url, sizeof search_url, "%s", v);
    }
    fclose(f);
}

static void session_save(void)
{
    char p[600];
    path_join(p, sizeof p, cfgdir, "session");
    FILE *f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "%d\n", cur);
    for (int i = 0; i < ntabs; i++) fprintf(f, "%s\t%s\n", tabs[i].url, tabs[i].title);
    fclose(f);
}

/* ------------------------------------------------------------------ CDP helpers */
static struct tab *T(void) { return cur >= 0 && cur < ntabs ? &tabs[cur] : NULL; }
static const char *S(void) { struct tab *t = T(); return t && t->live ? t->sess : NULL; }
static struct tab *tab_by_uid(int uid) { for (int i = 0; i < ntabs; i++) if (tabs[i].uid == uid) return &tabs[i]; return NULL; }
static struct tab *tab_by_tid(const char *tid) { for (int i = 0; i < ntabs; i++) if (*tabs[i].tid && !strcmp(tabs[i].tid, tid)) return &tabs[i]; return NULL; }
static struct tab *tab_by_sess(const char *s) { for (int i = 0; i < ntabs; i++) if (tabs[i].live && !strcmp(tabs[i].sess, s)) return &tabs[i]; return NULL; }

static void eval(const char *sess, cdp_cb cb, long ctx, const char *js)
{
    if (!sess) return;
    size_t n = strlen(js) * 2 + 16;
    char *b = malloc(n);
    if (!b) return;
    js_esc(b, 0, n, js);
    cdp_call(sess, cb, ctx, "Runtime.evaluate", "\"expression\":%s,\"returnByValue\":true,\"userGesture\":true,\"awaitPromise\":false", b);
    free(b);
}

static void evalf(const char *sess, cdp_cb cb, long ctx, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static void evalf(const char *sess, cdp_cb cb, long ctx, const char *fmt, ...)
{
    char *s = NULL;
    va_list ap;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) s = NULL;
    va_end(ap);
    if (s) { eval(sess, cb, ctx, s); free(s); }
}

static double cssx(int x) { return x / scale(); }
static double cssy(int y) { return (y - page_y()) / scale(); }

static void apply_metrics(struct tab *t)
{
    if (!t || !t->live) return;
    int w = t == T() ? css_w() : zoom_w[zoom_i];
    double dsf = (double)fb_w / w;
    int h = (int)(page_h() / dsf + 0.5);
    cdp_call(t->sess, NULL, 0, "Emulation.setDeviceMetricsOverride",
             "\"width\":%d,\"height\":%d,\"deviceScaleFactor\":%.5f,\"mobile\":%s,\"screenWidth\":%d,\"screenHeight\":%d",
             w, h, dsf, t->desktop ? "false" : "true", w, h);
    if (t->desktop)
        cdp_call(t->sess, NULL, 0, "Emulation.setUserAgentOverride",
                 "\"userAgent\":\"Mozilla/5.0 (X11; Linux aarch64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/156.0.0.0 Safari/537.36\","
                 "\"platform\":\"Linux aarch64\",\"userAgentMetadata\":{\"brands\":[{\"brand\":\"Chromium\",\"version\":\"156\"},{\"brand\":\"Google Chrome\",\"version\":\"156\"},{\"brand\":\"Not.A/Brand\",\"version\":\"99\"}],\"fullVersion\":\"156.0.0.0\",\"platform\":\"Linux\",\"platformVersion\":\"6.0\",\"architecture\":\"arm\",\"model\":\"\",\"mobile\":false}");
    else
        cdp_call(t->sess, NULL, 0, "Emulation.setUserAgentOverride",
                 "\"userAgent\":\"Mozilla/5.0 (Linux; Android 14; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/156.0.0.0 Mobile Safari/537.36\","
                 "\"platform\":\"Linux armv8l\",\"userAgentMetadata\":{\"brands\":[{\"brand\":\"Chromium\",\"version\":\"156\"},{\"brand\":\"Google Chrome\",\"version\":\"156\"},{\"brand\":\"Not.A/Brand\",\"version\":\"99\"}],\"fullVersion\":\"156.0.0.0\",\"platform\":\"Android\",\"platformVersion\":\"14.0\",\"architecture\":\"arm\",\"model\":\"K\",\"mobile\":true}");
    cdp_call(t->sess, NULL, 0, "Emulation.setScriptExecutionDisabled", "\"value\":%s", t->nojs ? "true" : "false");
}

static void screencast(struct tab *t, int on)
{
    if (!t || !t->live) return;
    if (on) {
        cdp_call(t->sess, NULL, 0, "Page.setWebLifecycleState", "\"state\":\"active\"");
        cdp_call(t->sess, NULL, 0, "Page.startScreencast",
                 "\"format\":\"jpeg\",\"quality\":60,\"maxWidth\":%d,\"maxHeight\":%d,\"everyNthFrame\":1", fb_w, fb_h);
    } else {
        cdp_call(t->sess, NULL, 0, "Page.stopScreencast", "");
    }
}

static void free_memory(int critical)
{
    for (int i = 0; i < ntabs; i++)
        if (tabs[i].live) {
            cdp_call(tabs[i].sess, NULL, 0, "Memory.simulatePressureNotification", "\"level\":\"%s\"", critical ? "critical" : "moderate");
            cdp_call(tabs[i].sess, NULL, 0, "HeapProfiler.collectGarbage", "");
        }
}

/* ------------------------------------------------------------------ tabs */
static void tab_discard(struct tab *t)
{
    if (!t->live && !*t->tid) return;
    if (*t->tid) cdp_call(NULL, NULL, 0, "Target.closeTarget", "\"targetId\":\"%s\"", t->tid);
    t->live = 0; t->tid[0] = 0; t->sess[0] = 0; t->loading = 0;
}

static void enforce_live_limit(void)
{
    int mem = mem_avail_mb();
    int limit = max_live;
    if (mem >= 0 && mem < 70) limit = 1;
    for (;;) {
        int live = 0, lru = -1;
        for (int i = 0; i < ntabs; i++)
            if (tabs[i].live || tabs[i].attaching) {
                live++;
                if (i != cur && tabs[i].live && (lru < 0 || tabs[i].used < tabs[lru].used)) lru = i;
            }
        if (live <= limit || lru < 0) break;
        tab_discard(&tabs[lru]);
    }
}

static void on_attached(const char *msg, long uid)
{
    struct tab *t = tab_by_uid((int)uid);
    char sess[48];
    if (js_str(js_get(msg, "result.sessionId"), sess, sizeof sess) <= 0) {
        if (t) { t->attaching = 0; ui_toast("Attach failed"); }
        return;
    }
    if (!t) { cdp_call(NULL, NULL, 0, "Target.detachFromTarget", "\"sessionId\":\"%s\"", sess); return; }
    snprintf(t->sess, sizeof t->sess, "%s", sess);
    t->live = 1; t->attaching = 0; t->crashed = 0;
    cdp_call(sess, NULL, 0, "Page.enable", "");
    cdp_call(sess, NULL, 0, "Page.setInterceptFileChooserDialog", "\"enabled\":true");
    apply_metrics(t);
    if (t == T()) { screencast(t, 1); page_have = 0; dirty = 1; }
    else cdp_call(sess, NULL, 0, "Page.setWebLifecycleState", "\"state\":\"frozen\"");
    cdp_call(sess, NULL, 0, "Runtime.runIfWaitingForDebugger", "");
    if (*t->pending) {
        char b[4200];
        js_esc(b, 0, sizeof b, t->pending);
        snprintf(t->url, sizeof t->url, "%s", t->pending);
        t->pending[0] = 0;
        cdp_call(sess, NULL, 0, "Page.navigate", "\"url\":%s", b);
        t->loading = 1;
    }
    enforce_live_limit();
}

static void on_created(const char *msg, long uid)
{
    struct tab *t = tab_by_uid((int)uid);
    char tid[48];
    pending_creates--;
    if (js_str(js_get(msg, "result.targetId"), tid, sizeof tid) <= 0) {
        if (t) { t->attaching = 0; ui_toast("Could not open tab"); }
        return;
    }
    if (!t) { cdp_call(NULL, NULL, 0, "Target.closeTarget", "\"targetId\":\"%s\"", tid); return; }
    snprintf(t->tid, sizeof t->tid, "%s", tid);
    cdp_call(NULL, on_attached, uid, "Target.attachToTarget", "\"targetId\":\"%s\",\"flatten\":true", tid);
}

static int engine_start(void);
static void tab_wake(struct tab *t)
{
    if (t->live || t->attaching) return;
    if (cdp_pid() <= 0 && engine_start() < 0) { ui_toast("Cannot start browser engine"); return; }
    char b[4200];
    js_esc(b, 0, sizeof b, *t->url ? t->url : "about:blank");
    t->attaching = 1; t->loading = 1;
    pending_creates++;
    cdp_call(NULL, on_created, t->uid, "Target.createTarget", "\"url\":%s,\"width\":%d,\"height\":%d", b, fb_w, page_h());
}

static void tab_activate(int i)
{
    if (i < 0 || i >= ntabs) return;
    struct tab *old = T();
    if (old && i != cur && old->live) {
        screencast(old, 0);
        cdp_call(old->sess, NULL, 0, "Page.setWebLifecycleState", "\"state\":\"frozen\"");
    }
    int changed = i != cur;
    cur = i;
    struct tab *t = T();
    t->used = now_ms();
    if (changed) page_have = 0;
    if (t->live) { apply_metrics(t); screencast(t, 1); }
    else tab_wake(t);
    if (mode == MODE_INSERT || mode == MODE_SELECT || mode == MODE_DRAG) mode = MODE_NAV;
    enforce_live_limit();
    if (changed) free_memory(0);
    session_save();
    dirty = 1;
}

static int tab_new(const char *url, int activate)
{
    if (ntabs >= MAXTABS) { ui_toast("Too many tabs (%d)", MAXTABS); return -1; }
    struct tab *t = &tabs[ntabs];
    memset(t, 0, sizeof *t);
    t->uid = next_uid++;
    snprintf(t->url, sizeof t->url, "%s", url ? url : "about:blank");
    t->used = now_ms();
    int i = ntabs++;
    if (activate) tab_activate(i);
    session_save();
    return i;
}

static void closed_push(const char *url)
{
    if (!*url || !strcmp(url, "about:blank")) return;
    if (nclosed == 8) { memmove(closed_urls, closed_urls + 1, sizeof closed_urls[0] * 7); nclosed--; }
    snprintf(closed_urls[nclosed++], sizeof closed_urls[0], "%s", url);
}

static void tab_close(int i)
{
    if (i < 0 || i >= ntabs) return;
    closed_push(tabs[i].url);
    tab_discard(&tabs[i]);
    memmove(tabs + i, tabs + i + 1, (ntabs - i - 1) * sizeof tabs[0]);
    ntabs--;
    if (cur > i || cur >= ntabs) cur--;
    if (ntabs == 0) { cur = -1; tab_new(*home_url ? home_url : "about:blank", 1); return; }
    if (cur < 0) cur = 0;
    int c = cur;
    cur = -1;
    tab_activate(c);
}

/* open a copy of the current tab right after it */
static void tab_dup(void)
{
    struct tab *t = T();
    if (!t) return;
    int i = tab_new(t->url, 0), at = cur + 1;
    if (i < 0) return;
    struct tab tmp = tabs[i];
    tmp.desktop = t->desktop; tmp.nojs = t->nojs;
    snprintf(tmp.title, sizeof tmp.title, "%s", t->title);
    memmove(tabs + at + 1, tabs + at, (i - at) * sizeof tabs[0]);
    tabs[at] = tmp;
    tab_activate(at);
}

/* swap tab i with its neighbour (dir -1 left, +1 right) */
static int tab_move(int i, int dir)
{
    int j = i + dir;
    if (i < 0 || i >= ntabs || j < 0 || j >= ntabs) return i;
    struct tab tmp = tabs[i];
    tabs[i] = tabs[j]; tabs[j] = tmp;
    if (cur == i) cur = j; else if (cur == j) cur = i;
    session_save();
    dirty = 1;
    return j;
}

static void tab_close_others(void)
{
    if (ntabs < 2) { ui_toast("Only one tab"); return; }
    int n = ntabs - 1;
    for (int i = 0; i < ntabs; i++)
        if (i != cur) { closed_push(tabs[i].url); tab_discard(&tabs[i]); }
    if (cur) tabs[0] = tabs[cur];
    ntabs = 1; cur = 0;
    session_save();
    ui_toast("Closed %d other tab%s", n, n == 1 ? "" : "s");
}

static void navigate(const char *url)
{
    struct tab *t = T();
    if (!t) { tab_new(url, 1); return; }
    snprintf(t->url, sizeof t->url, "%s", url);
    if (!t->live) {
        if (t->attaching) snprintf(t->pending, sizeof t->pending, "%s", url);
        else tab_wake(t);
        dirty = 1;
        return;
    }
    char b[4200];
    js_esc(b, 0, sizeof b, url);
    cdp_call(t->sess, NULL, 0, "Page.navigate", "\"url\":%s", b);
    t->loading = 1;
    dirty = 1;
}

static void resolve_input(const char *in, char *out, int n)
{
    while (*in == ' ') in++;
    int has_space = strchr(in, ' ') != NULL;
    if (strstr(in, "://") || !strncmp(in, "about:", 6) || !strncmp(in, "data:", 5) || !strncmp(in, "file:", 5))
        snprintf(out, n, "%s", in);
    else if (!has_space && (strchr(in, '.') || !strncmp(in, "localhost", 9)) && in[strlen(in) - 1] != '.')
        snprintf(out, n, "https://%s", in);
    else {
        int k = snprintf(out, n, "%s", search_url);
        for (const unsigned char *p = (const unsigned char *)in; *p && k < n - 4; p++) {
            if (isalnum(*p) || strchr("-_.~", *p)) out[k++] = *p;
            else if (*p == ' ') out[k++] = '+';
            else k += snprintf(out + k, n - k, "%%%02X", *p);
        }
        out[k] = 0;
    }
}

/* ------------------------------------------------------------------ mouse */
static void mouse_ev(const char *type, int x, int y, int clicks)
{
    const char *s = S();
    if (!s) return;
    cdp_call(s, NULL, 0, "Input.dispatchMouseEvent",
             "\"type\":\"%s\",\"x\":%.1f,\"y\":%.1f,\"button\":\"%s\",\"buttons\":%d,\"clickCount\":%d,\"pointerType\":\"mouse\"",
             type, cssx(x), cssy(y), clicks ? "left" : "none", !strcmp(type, "mousePressed") ? 1 : 0, clicks);
}

static void wheel(double dx, double dy)
{
    const char *s = S();
    if (!s) return;
    cdp_call(s, NULL, 0, "Input.dispatchMouseEvent",
             "\"type\":\"mouseWheel\",\"x\":%.1f,\"y\":%.1f,\"deltaX\":%.0f,\"deltaY\":%.0f,\"pointerType\":\"mouse\"",
             cssx(cx), cssy(cy), dx, dy);
}

static const char JS_FOCUS[] =
    "(function(){var e=document.activeElement;while(e&&e.shadowRoot&&e.shadowRoot.activeElement)e=e.shadowRoot.activeElement;"
    "if(!e)return 0;if(e.isContentEditable)return 1;var t=e.tagName;if(t=='TEXTAREA')return 1;if(t=='IFRAME')return 2;"
    "if(t=='INPUT'){var y=(e.getAttribute('type')||'text').toLowerCase();"
    "return ['checkbox','radio','button','submit','reset','file','image','range','color','hidden'].indexOf(y)<0?1:0}return 0})()";

static long focus_check_at;
static void on_focus(const char *msg, long ctx)
{
    int v = (int)js_num(js_get(msg, "result.result.value"), 0);
    if (v == 1 && mode == MODE_NAV) { mode = MODE_INSERT; ui_toast("Typing into page - Esc to stop"); }
    else if (v == 2 && ctx && mode == MODE_NAV) { mode = MODE_INSERT; ui_toast("Typing into frame - Esc to stop"); }
}

/* select popups are not rendered by headless Chromium; show our own list */
static char sel_items_buf[1];
static void open_select(const char *opts, int selected);

static struct { int active, x, y, newtab, insert; long deadline; int seq; } clk;

static void click_now(int x, int y)
{
    mouse_ev("mouseMoved", x, y, 0);
    mouse_ev("mousePressed", x, y, 1);
    mouse_ev("mouseReleased", x, y, 1);
    focus_check_at = now_ms() + 350;
}

static void on_hit(const char *msg, long seq)
{
    if (!clk.active || seq != clk.seq) return;
    clk.active = 0;
    const char *v = js_get(msg, "result.result.value");
    char t[16] = "", href[2048] = "";
    js_str(js_get(v, "t"), t, sizeof t);
    js_str(js_get(v, "h"), href, sizeof href);
    if (!strcmp(t, "select")) { open_select(js_get(v, "o"), (int)js_num(js_get(v, "s"), 0)); return; }
    if (clk.newtab) {
        if (*href) { tab_new(href, 0); ui_toast("Opened in background tab (%d)", ntabs); }
        else ui_toast("No link here");
        return;
    }
    if (!strcmp(t, "video") && auto_video && video_available()) {
        struct tab *tb = T();
        if (tb && video_is_url(*href ? href : tb->url)) { video_open(*href ? href : tb->url, NULL, tb->title); return; }
    }
    click_now(clk.x, clk.y);
    if (clk.insert) focus_check_at = now_ms() + 350;
}

static void do_click(int newtab, int insert)
{
    const char *s = S();
    if (!s) return;
    clk.active = 1; clk.x = cx; clk.y = cy; clk.newtab = newtab; clk.insert = insert;
    clk.seq++; clk.deadline = now_ms() + 400;
    evalf(s, on_hit, clk.seq,
          "(function(x,y){var v=window.visualViewport;if(v){x=x/v.scale+v.offsetLeft;y=y/v.scale+v.offsetTop;}"
          "var e=document.elementFromPoint(x,y);"
          "while(e&&e.shadowRoot){var f=e.shadowRoot.elementFromPoint(x,y);if(!f||f===e)break;e=f;}"
          "var r={t:''};for(var n=e;n;n=n.parentElement||(n.getRootNode&&n.getRootNode().host)){"
          "if(n.tagName=='SELECT'&&!n.disabled){var o=[];for(var i=0;i<n.options.length;i++)o.push((n.options[i].label||n.options[i].text).trim().slice(0,80));"
          "window.__zbSel=n;return {t:'select',o:o,s:n.selectedIndex};}"
          "if(n.tagName=='VIDEO')r.t='video';"
          "if(n.tagName=='A'&&n.href){r.h=n.href;break;}}return r;})(%.1f,%.1f)",
          cssx(cx), cssy(cy));
}

/* ------------------------------------------------------------------ list overlay */
struct listview {
    char title[96];
    int n, sel, top;
    char **items, **right;
    int (*act)(int idx, struct keyev k);    /* returns 1 to close the list */
    const char *footer;
};
static struct listview L;

static void list_free(void)
{
    for (int i = 0; i < L.n; i++) { free(L.items[i]); if (L.right) free(L.right[i]); }
    free(L.items); free(L.right);
    memset(&L, 0, sizeof L);
}

static void list_open(const char *title, int n, int (*act)(int, struct keyev), const char *footer)
{
    list_free();
    snprintf(L.title, sizeof L.title, "%s", title);
    L.items = calloc(n ? n : 1, sizeof(char *));
    L.right = calloc(n ? n : 1, sizeof(char *));
    L.act = act; L.footer = footer;
    mode = MODE_LIST;
    dirty = 1;
}

static void list_add(const char *s, const char *right)
{
    L.items[L.n] = xstrdup(s);
    L.right[L.n] = xstrdup(right);
    L.n++;
}

static int list_rows(void) { return (fb_h - 13 - (L.footer ? 11 : 0)) / 12; }

static void list_key(struct keyev k)
{
    int rows = list_rows();
    int c = k.key;
    if (c == 27) { list_free(); mode = MODE_NAV; dirty = 1; return; }
    if (c == K_UP || (c == 'f' && !(L.act == NULL))) { if (L.n) L.sel = (L.sel - 1 + L.n) % L.n; }
    else if (c == K_DOWN || c == 'x') { if (L.n) L.sel = (L.sel + 1) % L.n; }
    else if (c == K_PGUP) { L.sel -= rows; if (L.sel < 0) L.sel = 0; }
    else if (c == K_PGDN) { L.sel += rows; if (L.sel >= L.n) L.sel = L.n - 1; }
    else if (L.act) {
        if (L.act(L.sel, k)) { list_free(); if (mode == MODE_LIST) mode = MODE_NAV; }
    }
    if (L.sel < 0) L.sel = 0;
    if (L.sel < L.top) L.top = L.sel;
    if (L.sel >= L.top + rows) L.top = L.sel - rows + 1;
    dirty = 1;
}

static void draw_list(void)
{
    fb_fill(0, 0, fb_w, fb_h, 0x0841);
    fb_fill(0, 0, fb_w, 12, C_ACC);
    fb_textn(F_SM, 3, 0, fb_w - 3, L.title, C_BG, C_ACC);
    int rows = list_rows();
    for (int r = 0; r < rows && L.top + r < L.n; r++) {
        int i = L.top + r, y = 13 + r * 12;
        uint16_t bg = i == L.sel ? C_SEL : 0x0841;
        fb_fill(0, y, fb_w, 12, bg);
        int rw = L.right && L.right[i] && *L.right[i] ? text_width(F_SM, L.right[i]) + 6 : 0;
        if (rw > 120) rw = 120;
        fb_textn(F_SM, 4, y, fb_w - 6 - rw, L.items[i], i == L.sel ? C_FG : 0xCE59, bg);
        if (rw) fb_textn(F_SM, fb_w - rw, y, fb_w - 4, L.right[i], i == L.sel ? C_YEL : C_DIM, bg);
    }
    if (L.n > rows) {          /* position bar */
        int h = rows * 12, bh = h * rows / L.n, by = 13 + (h - bh) * L.top / (L.n - rows);
        fb_fill(fb_w - 2, 13, 2, h, 0x2104);
        fb_fill(fb_w - 2, by, 2, bh < 4 ? 4 : bh, C_DIM);
    }
    if (!L.n) fb_textn(F_SM, 8, 30, fb_w, "(empty)", C_DIM, 0x0841);
    if (L.footer) {
        fb_fill(0, fb_h - 11, fb_w, 11, 0x18C3);
        fb_textn(F_TINY, 3, fb_h - 10, fb_w - 2, L.footer, 0xBDF7, 0x18C3);
    }
}

/* select element */
static int select_act(int idx, struct keyev k)
{
    if (k.key != '\r' && k.key != ' ') return 0;
    evalf(S(), NULL, 0, "(function(i){var s=window.__zbSel;if(!s)return;s.selectedIndex=i;s.focus();"
          "s.dispatchEvent(new Event('input',{bubbles:true}));s.dispatchEvent(new Event('change',{bubbles:true}));})(%d)", idx);
    return 1;
}

static void open_select(const char *opts, int selected)
{
    int n = 0;
    for (const char *e = js_arr_first(opts); e; e = js_arr_next(e)) n++;
    list_open("Choose an option", n, select_act, "F/X move  Enter choose  Esc cancel");
    char buf[256];
    for (const char *e = js_arr_first(opts); e; e = js_arr_next(e)) { js_str(e, buf, sizeof buf); list_add(buf, ""); }
    L.sel = selected >= 0 && selected < n ? selected : 0;
    L.top = L.sel > 5 ? L.sel - 5 : 0;
    (void)sel_items_buf;
}

/* ------------------------------------------------------------------ line editor */
struct line { char s[2048]; int len, pos, fresh; };

static void line_set(struct line *l, const char *s)
{
    snprintf(l->s, sizeof l->s, "%s", s);
    l->len = l->pos = strlen(l->s);
    l->fresh = 1;
}

static void line_ins(struct line *l, const char *u, int n)
{
    if (l->fresh) { l->len = l->pos = 0; l->s[0] = 0; l->fresh = 0; }
    if (l->len + n >= (int)sizeof l->s) return;
    memmove(l->s + l->pos + n, l->s + l->pos, l->len - l->pos + 1);
    memcpy(l->s + l->pos, u, n);
    l->pos += n; l->len += n;
}

/* paste the first line of the clipboard */
static void line_paste(struct line *l)
{
    int len;
    char *d = clip_get(0, &len);
    if (!d || !len) { free(d); ui_toast("Clipboard is empty"); return; }
    char *p = d;
    while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
    int n = strcspn(p, "\r\n");
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
    if (n > (int)sizeof l->s - 1 - l->len) n = sizeof l->s - 1 - l->len;
    while (n > 0 && (p[n] & 0xC0) == 0x80) n--;          /* whole UTF-8 chars */
    for (int i = 0; i < n; i++) if (p[i] == '\t') p[i] = ' ';
    line_ins(l, p, n);
    free(d);
}

static void line_bs(struct line *l)
{
    if (l->pos == 0) return;
    int p = l->pos;
    while (p > 0 && (l->s[--p] & 0xC0) == 0x80) {}
    memmove(l->s + p, l->s + l->pos, l->len - l->pos + 1);
    l->len -= l->pos - p; l->pos = p;
}

/* returns 1 if the key edited the line */
static int line_key(struct line *l, struct keyev k)
{
    int c = k.key;
    if (ime_on && !input_vnimed() && !(k.mods & (M_CTRL | M_ALT)) && c < 0x10000) {
        char out[4 * VN_MAX];
        int bs;
        if (l->fresh) vn_reset(&ime);
        if (vn_key(&ime, c, &bs, out, sizeof out)) {
            if (l->fresh) { l->len = l->pos = 0; l->s[0] = 0; l->fresh = 0; }
            while (bs-- > 0) line_bs(l);
            line_ins(l, out, strlen(out));
            return 1;
        }
    } else vn_reset(&ime);
    if (c == K_LEFT) { l->fresh = 0; while (l->pos > 0 && (l->s[--l->pos] & 0xC0) == 0x80) {} return 1; }
    if (c == K_RIGHT) { l->fresh = 0; if (l->pos < l->len) { l->pos++; while (l->pos < l->len && (l->s[l->pos] & 0xC0) == 0x80) l->pos++; } return 1; }
    if (c == K_HOME) { l->fresh = 0; l->pos = 0; return 1; }
    if (c == K_END) { l->fresh = 0; l->pos = l->len; return 1; }
    if (c == 127 || c == '\b') {
        if (l->fresh) { l->len = l->pos = 0; l->s[0] = 0; l->fresh = 0; return 1; }
        if (k.mods & M_ALT) {           /* delete word */
            int p = l->pos;
            while (p > 0 && l->s[p - 1] == ' ') p--;
            while (p > 0 && l->s[p - 1] != ' ' && l->s[p - 1] != '/' && l->s[p - 1] != '.') p--;
            memmove(l->s + p, l->s + l->pos, l->len - l->pos + 1);
            l->len -= l->pos - p; l->pos = p;
            return 1;
        }
        line_bs(l);
        return 1;
    }
    if (c == K_DEL) {
        if (l->pos >= l->len) return 1;
        int p = l->pos + 1;
        while (p < l->len && (l->s[p] & 0xC0) == 0x80) p++;
        memmove(l->s + l->pos, l->s + p, l->len - p + 1);
        l->len -= p - l->pos;
        return 1;
    }
    if (c >= 0x20 && c < 0x10000 && c != 127) {
        if (k.mods & M_CTRL) {
            if (c == 'u' || c == 'U') { l->len = l->pos = 0; l->s[0] = 0; }
            if (c == 'a' || c == 'A') l->pos = 0;
            if (c == 'e' || c == 'E') l->pos = l->len;
            if (c == 'v' || c == 'V') line_paste(l);
            if ((c == 'c' || c == 'C') && l->len && clip_add(l->s, l->len) == 0) ui_toast("Copied");
            return 1;
        }
        char u[4]; int n;
        if (c < 0x80) { u[0] = c; n = 1; }
        else if (c < 0x800) { u[0] = 0xC0 | c >> 6; u[1] = 0x80 | (c & 63); n = 2; }
        else { u[0] = 0xE0 | c >> 12; u[1] = 0x80 | (c >> 6 & 63); u[2] = 0x80 | (c & 63); n = 3; }
        line_ins(l, u, n);
        return 1;
    }
    return 0;
}

static void draw_line(struct line *l, int x, int y, int w, uint16_t fg, uint16_t bg)
{
    const struct font *f = F_SM;
    fb_fill(x, y, w, 12, bg);
    /* scroll so the cursor is visible */
    int chars_before = 0;
    for (int i = 0; i < l->pos; i++) if ((l->s[i] & 0xC0) != 0x80) chars_before++;
    int vis = (w - 4) / f->w, skip = chars_before > vis - 2 ? chars_before - (vis - 2) : 0;
    const char *p = l->s;
    for (int i = 0; i < skip && *p; ) { p++; if ((*p & 0xC0) != 0x80) i++; }
    if (l->fresh && l->len) {
        int tw = text_width(f, p);
        fb_fill(x + 2, y + 1, tw < w - 4 ? tw : w - 4, 10, C_SEL);
        fb_textn(f, x + 2, y, x + w - 2, p, C_FG, TRANSPARENT);
    } else fb_textn(f, x + 2, y, x + w - 2, p, fg, bg);
    int cxp = x + 2 + (chars_before - skip) * f->w;
    if (!l->fresh) fb_fill(cxp, y + 1, 1, 10, C_YEL);
}

/* ------------------------------------------------------------------ URL bar */
static struct line url_line;
static int url_newtab, url_sel = -1, url_nsug;
static char *url_sug[10], *url_sugt[10];

static void url_suggest(void)
{
    url_nsug = 0;
    url_sel = -1;
    const char *q = url_line.fresh ? "" : url_line.s;
    /* bookmarks first, then history newest first */
    for (int i = 0; i < nbm && url_nsug < 10; i++)
        if (ci_contains(bm_url[i], q) || ci_contains(bm_title[i], q)) { url_sug[url_nsug] = bm_url[i]; url_sugt[url_nsug++] = bm_title[i]; }
    for (int i = nhist - 1; i >= 0 && url_nsug < 10; i--) {
        if (!(ci_contains(hist_url[i], q) || ci_contains(hist_title[i], q))) continue;
        int dup = 0;
        for (int j = 0; j < url_nsug; j++) if (!strcmp(url_sug[j], hist_url[i])) dup = 1;
        if (!dup) { url_sug[url_nsug] = hist_url[i]; url_sugt[url_nsug++] = hist_title[i]; }
    }
}

static void url_open(int newtab)
{
    struct tab *t = T();
    url_newtab = newtab;
    line_set(&url_line, !newtab && t && strcmp(t->url, "about:blank") ? t->url : "");
    mode = MODE_URL;
    url_suggest();
    dirty = 1;
}

static void url_key(struct keyev k)
{
    int c = k.key;
    if (c == 27) { mode = MODE_NAV; dirty = 1; return; }
    if (c == K_UP) { if (url_nsug) url_sel = url_sel <= 0 ? url_nsug - 1 : url_sel - 1; dirty = 1; return; }
    if (c == K_DOWN) { if (url_nsug) url_sel = (url_sel + 1) % url_nsug; dirty = 1; return; }
    if (c == '\t' && url_sel >= 0) { line_set(&url_line, url_sug[url_sel]); url_line.fresh = 0; url_suggest(); dirty = 1; return; }
    if (c == '\r') {
        char dest[4096];
        if (url_sel >= 0) snprintf(dest, sizeof dest, "%s", url_sug[url_sel]);
        else if (!*url_line.s) { mode = MODE_NAV; dirty = 1; return; }
        else resolve_input(url_line.s, dest, sizeof dest);
        mode = MODE_NAV;
        if (url_newtab || (k.mods & M_SHIFT) || !T()) tab_new(dest, 1);
        else navigate(dest);
        dirty = 1;
        return;
    }
    if (line_key(&url_line, k)) { url_suggest(); dirty = 1; }
}

static void draw_url(void)
{
    fb_fill(0, 0, fb_w, fb_h, 0x0841);
    fb_fill(0, 0, fb_w, 14, C_ACC);
    fb_textn(F_TINY, 2, 3, 40, url_newtab ? "NEW" : "GO", C_BG, C_ACC);
    draw_line(&url_line, 22, 1, fb_w - 24, C_FG, C_BG);
    int y = 16;
    for (int i = 0; i < url_nsug && y + 12 <= fb_h - 11; i++, y += 15) {
        uint16_t bg = i == url_sel ? C_SEL : 0x0841;
        fb_fill(0, y, fb_w, 15, bg);
        const char *u = url_sug[i];
        if (!strncmp(u, "https://", 8)) u += 8;
        fb_textn(F_SM, 4, y, fb_w - 4, *url_sugt[i] ? url_sugt[i] : u, C_FG, bg);
        fb_textn(F_TINY, 4, y + 10, fb_w - 4, u, i == url_sel ? C_YEL : 0x5ACB, TRANSPARENT);
    }
    fb_fill(0, fb_h - 11, fb_w, 11, 0x18C3);
    fb_keybar(2, fb_h - 11, fb_w, "Enter:@rgo Sh+Enter:new_tab Fn+F/X:pick Tab:fill Esc:cancel", 0x18C3);
}

/* ------------------------------------------------------------------ hints */
#define MAXHINT 160
static struct { int x, y, lx, ly, kind; char lab[3]; } hints[MAXHINT];
static int nhints, hint_newtab;
static char hint_typed[3];
static const char HINT_CH[] = "asdfjklghqwertyuiopzxcvbnm";

static void on_hints(const char *msg, long ctx)
{
    if (mode != MODE_HINT) return;
    const char *arr = js_get(msg, "result.result.value");
    nhints = 0;
    double s = scale();
    for (const char *e = js_arr_first(arr); e && nhints < MAXHINT; e = js_arr_next(e)) {
        const char *v = js_arr_first(e);
        double a[5] = {0};
        for (int i = 0; i < 5 && v; i++, v = js_arr_next(v)) a[i] = js_num(v, 0);
        hints[nhints].x = (int)(a[0] * s);
        hints[nhints].y = page_y() + (int)(a[1] * s);
        hints[nhints].lx = (int)(a[2] * s);
        hints[nhints].ly = page_y() + (int)(a[3] * s);
        hints[nhints].kind = (int)a[4];
        nhints++;
    }
    int two = nhints > 26;
    for (int i = 0; i < nhints; i++) {
        if (two) { hints[i].lab[0] = HINT_CH[i / 26 % 26]; hints[i].lab[1] = HINT_CH[i % 26]; hints[i].lab[2] = 0; }
        else { hints[i].lab[0] = HINT_CH[i]; hints[i].lab[1] = 0; }
    }
    if (!nhints) { mode = MODE_NAV; ui_toast("No clickable elements visible"); }
    dirty = 1;
}

static void hints_start(int newtab)
{
    if (!S()) return;
    mode = MODE_HINT; nhints = 0; hint_newtab = newtab; hint_typed[0] = 0;
    eval(S(), on_hints, 0,
         "(function(){var W=innerWidth,H=innerHeight,r=[];"
         "var q='a[href],button,input:not([type=hidden]),select,textarea,summary,[onclick],[role=button],[role=link],"
         "[role=tab],[role=menuitem],[role=checkbox],[role=option],[role=switch],[contenteditable=\"\"],[contenteditable=true],"
         "[tabindex]:not([tabindex=\"-1\"]),label[for]';"
         "var els=document.querySelectorAll(q);"
         "for(var i=0;i<els.length&&r.length<160;i++){var e=els[i],rs=e.getClientRects(),ok=0,x,y,l,t;"
         "for(var m=0;m<rs.length&&!ok;m++){var b=rs[m];"
         "if(b.width<2||b.height<2||b.bottom<=0||b.right<=0||b.top>=H||b.left>=W)continue;"
         "l=Math.max(0,b.left);t=Math.max(0,b.top);var pts=[[(l+Math.min(W,b.right))/2,(t+Math.min(H,b.bottom))/2],[l+2,t+2]];"
         "for(var q2=0;q2<2&&!ok;q2++){var h=document.elementFromPoint(pts[q2][0],pts[q2][1]);"
         "if(h&&(h===e||e.contains(h)||(h.shadowRoot&&h===e))){ok=1;x=pts[q2][0];y=pts[q2][1];}}}"
         "if(!ok)continue;"
         "var k=e.tagName=='A'?0:(e.tagName=='INPUT'||e.tagName=='TEXTAREA'||e.isContentEditable)?1:e.tagName=='SELECT'?2:3;"
         "var dup=0;for(var j=0;j<r.length;j++)if(Math.abs(r[j][2]-l)<4&&Math.abs(r[j][3]-t)<4){dup=1;break;}"
         "if(!dup)r.push([x,y,l,t,k]);}"
         "var v=window.visualViewport,s=v?v.scale:1,ox=v?v.offsetLeft:0,oy=v?v.offsetTop:0;"
         "return r.map(function(a){return [Math.round((a[0]-ox)*s),Math.round((a[1]-oy)*s),Math.round((a[2]-ox)*s),Math.round((a[3]-oy)*s),a[4]]});})()");
    dirty = 1;
}

static void hint_key(struct keyev k)
{
    int c = k.key;
    if (c == 27) { mode = MODE_NAV; dirty = 1; return; }
    if (c == 127) { int n = strlen(hint_typed); if (n) hint_typed[n - 1] = 0; else mode = MODE_NAV; dirty = 1; return; }
    if (c >= 'A' && c <= 'Z') c += 32;
    if (!strchr(HINT_CH, c) || !c) return;
    int n = strlen(hint_typed);
    if (n >= 2) return;
    hint_typed[n] = c; hint_typed[n + 1] = 0;
    int match = -1, count = 0;
    for (int i = 0; i < nhints; i++)
        if (!strncmp(hints[i].lab, hint_typed, n + 1)) { count++; if (!strcmp(hints[i].lab, hint_typed)) match = i; }
    if (!count) { hint_typed[n] = 0; return; }
    if (match >= 0) {
        mode = MODE_NAV;
        cx = hints[match].x; cy = hints[match].y;
        do_click(hint_newtab, hints[match].kind == 1);
    }
    dirty = 1;
}

static void draw_hints(void)
{
    int n = strlen(hint_typed);
    for (int i = 0; i < nhints; i++) {
        if (n && strncmp(hints[i].lab, hint_typed, n)) continue;
        int w = strlen(hints[i].lab) * F_TINY->w + 3, x = hints[i].lx, y = hints[i].ly;
        if (x + w > fb_w) x = fb_w - w;
        if (y + 10 > fb_h) y = fb_h - 10;
        if (y < page_y()) y = page_y();
        uint16_t bg = hints[i].kind == 1 ? 0x87F0 : C_YEL;
        fb_fill(x, y, w, 10, 0x0000);
        fb_fill(x + 1, y, w - 1, 9, bg);
        fb_textn(F_TINY, x + 2, y, x + w, hints[i].lab + n, 0x0000, bg);
        if (n) fb_textn(F_TINY, x + 2, y, x + w, "", 0, bg);
    }
}

/* ------------------------------------------------------------------ find */
static struct line find_line;
static void on_find(const char *msg, long ctx)
{
    if (!js_bool(js_get(msg, "result.result.value"))) ui_toast("Not found: %s", find_line.s);
}
static void find_key(struct keyev k)
{
    if (k.key == 27) { mode = MODE_NAV; dirty = 1; return; }
    if (k.key == '\r') {
        char b[4200];
        js_esc(b, 0, sizeof b, find_line.s);
        evalf(S(), on_find, 0, "window.find(%s,false,%s,true,false,false,false)", b, (k.mods & M_SHIFT) ? "true" : "false");
        find_line.fresh = 0;
        return;
    }
    if (line_key(&find_line, k)) dirty = 1;
}

/* ------------------------------------------------------------------ JS dialogs */
static struct { char sess[48], type[16], msg[1024]; struct line in; } dlg;

static void dialog_answer(int accept)
{
    char b[4200];
    js_esc(b, 0, sizeof b, dlg.in.s);
    cdp_call(dlg.sess, NULL, 0, "Page.handleJavaScriptDialog", "\"accept\":%s,\"promptText\":%s", accept ? "true" : "false", b);
    mode = MODE_NAV;
    dirty = 1;
}

static void dialog_key(struct keyev k)
{
    int prompt = !strcmp(dlg.type, "prompt");
    if (k.key == '\r') dialog_answer(1);
    else if (k.key == 27) dialog_answer(!strcmp(dlg.type, "alert"));
    else if (!prompt && (k.key == 'y' || k.key == 'Y')) dialog_answer(1);
    else if (!prompt && (k.key == 'n' || k.key == 'N')) dialog_answer(0);
    else if (prompt && line_key(&dlg.in, k)) dirty = 1;
}

static int draw_wrapped(const struct font *f, int x, int y, int w, int maxl, const char *s, uint16_t fg, uint16_t bg)
{
    int cols = w / f->w, lines = 0;
    char buf[256];
    while (*s && lines < maxl) {
        int n = 0, lastsp = -1, bytes = 0, i = 0;
        const char *p = s;
        while (*p && *p != '\n' && n < cols) {
            uint32_t c; const char *q = utf8_next(p, &c);
            if (c == ' ') { lastsp = i; }
            i += q - p; p = q; n++;
        }
        bytes = i;
        if (*p && *p != '\n' && lastsp > 0) bytes = lastsp + 1;
        int cp = bytes < (int)sizeof buf - 1 ? bytes : (int)sizeof buf - 1;
        memcpy(buf, s, cp); buf[cp] = 0;
        fb_textn(f, x, y + lines * f->h, x + w, buf, fg, bg);
        s += bytes;
        if (*s == '\n') s++;
        lines++;
    }
    return lines;
}

static void draw_dialog(void)
{
    int x = 10, y = 22, w = fb_w - 20, h = fb_h - 44;
    fb_blend(0, 0, fb_w, fb_h, 0x0000);
    fb_fill(x, y, w, h, 0x2945);
    fb_fill(x, y, w, 12, C_ACC);
    fb_textn(F_SM, x + 4, y, x + w, !strcmp(dlg.type, "confirm") ? "Confirm" : !strcmp(dlg.type, "prompt") ? "Prompt" :
             !strcmp(dlg.type, "beforeunload") ? "Leave page?" : "Alert", C_BG, C_ACC);
    draw_wrapped(F_SM, x + 4, y + 14, w - 8, !strcmp(dlg.type, "prompt") ? 5 : 7, dlg.msg, C_FG, 0x2945);
    if (!strcmp(dlg.type, "prompt")) draw_line(&dlg.in, x + 4, y + h - 26, w - 8, C_FG, C_BG);
    fb_textn(F_TINY, x + 4, y + h - 11, x + w, !strcmp(dlg.type, "alert") ? "Enter OK" : "Enter/Y OK   Esc/N Cancel", C_YEL, 0x2945);
}

/* ------------------------------------------------------------------ clipboard
 * One clipboard shared with zeroterm, ztcopy/ztpaste and the web page (clip.c).
 * Text from the page is read with JavaScript; pasting uses Input.insertText so
 * it works in any text field, even where the page blocks the paste event. */
#define JS_VV "var v=window.visualViewport;if(v){x=x/v.scale+v.offsetLeft;y=y/v.scale+v.offsetTop;}"
#define JS_CARET "function P(x,y){var r=document.caretRangeFromPoint(x,y);return r?[r.startContainer,r.startOffset]:null}"

static int u8chars(const char *s, int n) { int c = 0; for (int i = 0; i < n; i++) if ((s[i] & 0xC0) != 0x80) c++; return c; }

static void copy_buf(const char *s, int n)
{
    if (n <= 0) { ui_toast("Nothing to copy"); return; }
    if (clip_add(s, n) == 0) ui_toast("Copied %d chars", u8chars(s, n));
    else ui_toast("Could not save the clipboard");
}

static void on_copy(const char *msg, long what)
{
    const char *v = js_get(msg, "result.result.value");
    char *b = malloc(CLIP_MAX + 1);
    if (!b) return;
    int n = js_str(v, b, CLIP_MAX + 1);
    if (n > CLIP_MAX) n = CLIP_MAX;
    while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == ' ')) n--;
    if (n > 0) copy_buf(b, n);
    else ui_toast(what == 1 ? "No link here" : "Nothing selected - V to select text");
    free(b);
}

/* selected text, also inside a focused input/textarea */
static const char JS_GETSEL[] =
    "(function(){var e=document.activeElement;while(e&&e.shadowRoot&&e.shadowRoot.activeElement)e=e.shadowRoot.activeElement;"
    "try{if(e&&(e.tagName=='TEXTAREA'||e.tagName=='INPUT')&&e.selectionEnd>e.selectionStart)"
    "return e.value.substring(e.selectionStart,e.selectionEnd)}catch(x){}return String(getSelection())})()";

static void copy_selection(void) { if (S()) eval(S(), on_copy, 0, JS_GETSEL); }

static void copy_url(void)
{
    struct tab *t = T();
    if (t && *t->url) copy_buf(t->url, strlen(t->url));
}

static void copy_link(void)
{
    if (!S()) return;
    evalf(S(), on_copy, 1,
          "(function(x,y){" JS_VV "var e=document.elementFromPoint(x,y);"
          "while(e&&e.shadowRoot){var f=e.shadowRoot.elementFromPoint(x,y);if(!f||f===e)break;e=f;}"
          "for(var n=e;n;n=n.parentElement||(n.getRootNode&&n.getRootNode().host)){"
          "if(n.tagName=='A'&&n.href)return n.href;if((n.tagName=='IMG'||n.tagName=='VIDEO')&&n.currentSrc)return n.currentSrc;}"
          "return ''})(%.1f,%.1f)", cssx(cx), cssy(cy));
}

/* type text into the focused field of the page */
static void page_insert(const char *s, int n)
{
    const char *sess = S();
    if (!sess || n <= 0) return;
    char *t = strndup(s, n);
    size_t cap = (size_t)n * 6 + 16;
    char *b = malloc(cap);
    if (t && b) {
        js_esc(b, 0, cap, t);
        cdp_call(sess, NULL, 0, "Input.insertText", "\"text\":%s", b);
        ui_toast("Pasted %d chars", u8chars(s, n));
    }
    free(t); free(b);
}

static char *paste_buf;
static int paste_len;
static void on_paste_focus(const char *msg, long ctx)
{
    int v = (int)js_num(js_get(msg, "result.result.value"), 0);
    if (v && paste_buf) {
        page_insert(paste_buf, paste_len);
        if (mode == MODE_NAV) mode = MODE_INSERT;
    } else ui_toast("Click a text field first (I), then paste");
    free(paste_buf); paste_buf = NULL;
}

/* paste only when a text field has focus, otherwise the text would vanish */
static void paste_text(const char *s, int n)
{
    if (!S()) { ui_toast("No page"); return; }
    if (n <= 0) { ui_toast("Clipboard is empty"); return; }
    if (mode == MODE_INSERT) { page_insert(s, n); return; }
    free(paste_buf);
    paste_buf = malloc(n);
    if (!paste_buf) return;
    memcpy(paste_buf, s, n); paste_len = n;
    eval(S(), on_paste_focus, 0, JS_FOCUS);
}

static void paste_clip(void)
{
    int len;
    char *d = clip_get(0, &len);
    paste_text(d ? d : "", d ? len : 0);
    free(d);
}

void http_type(const char *s, int n) { paste_text(s, n); }

/* clipboard history */
static int clip_ids[CLIP_KEEP + 8];
static int clip_act(int idx, struct keyev k);
static void clips_show(void)
{
    int n = clip_list(clip_ids, CLIP_KEEP + 8);
    list_open("Clipboard (newest = current)", n, clip_act, "Enter paste  O open  C make current  W/Del delete");
    for (int i = 0; i < n; i++) {
        int len;
        char *d = clip_get(clip_ids[i], &len), pv[200], r[24];
        int k = 0;
        const char *p = d ? d : "";
        for (; *p && k < (int)sizeof pv - 1; p++) {
            char c = *p == '\n' || *p == '\t' || *p == '\r' ? ' ' : *p;
            if (c == ' ' && (k == 0 || pv[k - 1] == ' ')) continue;
            pv[k++] = c;
        }
        if ((*p & 0xC0) == 0x80) {                  /* cut inside a UTF-8 char */
            while (k > 0 && (pv[k - 1] & 0xC0) == 0x80) k--;
            if (k > 0) k--;
        }
        pv[k] = 0;
        snprintf(r, sizeof r, "%s%d", i == 0 ? "* " : "", d ? u8chars(d, len) : 0);
        list_add(*pv ? pv : "(blank)", r);
        free(d);
    }
}

static int clip_act(int idx, struct keyev k)
{
    int c = k.key, n = L.n, len;
    if (idx >= n) return 0;
    int id = clip_ids[idx];
    if (c == '\r') {
        char *d = clip_get(id, &len);
        mode = MODE_NAV;
        paste_text(d ? d : "", d ? len : 0);
        free(d);
        return 1;
    }
    if (c == 'o' || c == 'O') {
        char *d = clip_get(id, &len), dest[4096];
        if (!d) return 1;
        char *p = d;
        while (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') p++;
        p[strcspn(p, "\r\n")] = 0;
        if (*p) {
            resolve_input(p, dest, sizeof dest);
            mode = MODE_NAV;
            if (c == 'O') tab_new(dest, 1); else navigate(dest);
        }
        free(d);
        return 1;
    }
    if (c == 'c' || c == ' ') { clip_use(id); clips_show(); ui_toast("Made current"); return 0; }
    if (c == 'w' || c == K_DEL || c == 127) {
        clip_del(id);
        clips_show();
        L.sel = idx < L.n ? idx : L.n - 1;
        if (L.sel < 0) L.sel = 0;
    }
    return 0;
}

/* web clipboard: QR code with the page address */
static uint8_t *qr_m;
static int qr_n;
static char qr_url[96];
#define HTTP_IDLE_MS (10 * 60 * 1000)

static void qr_show(void)
{
    if (!http_running() && http_start(8090) < 0) { ui_toast("Cannot start web server"); return; }
    free(qr_m); qr_m = NULL; qr_n = 0;
    if (http_url(qr_url, sizeof qr_url)) qr_n = qr_encode(qr_url, &qr_m);
    else qr_url[0] = 0;
    mode = MODE_QR;
    dirty = 1;
}

static void web_stop(void) { if (http_running()) { http_stop(); ui_toast("Web clipboard off"); } else ui_toast("Web clipboard is not running"); }

static void qr_key(struct keyev k)
{
    int c = k.key;
    if (c == 'x' || c == 'X') { http_stop(); ui_toast("Web clipboard off"); }
    else if (c != 27 && c != '\r' && c != 'q' && c != K_HELP) return;
    mode = MODE_NAV;
    dirty = 1;
}

static void draw_qr(void)
{
    const uint16_t bg = 0x10A2;
    int tx = fb_h + 6, y = 4, cpl = (fb_w - tx - 2) / F_SM->w;
    fb_fill(0, 0, fb_w, fb_h, bg);
    if (!*qr_url) {
        fb_textn(F_MD, 10, 50, fb_w, "No network", C_FG, bg);
        fb_textn(F_SM, 10, 72, fb_w, "Connect to Wi-Fi first.  Esc: close", C_DIM, bg);
        return;
    }
    if (qr_n) {
        int sc = fb_h / (qr_n + 4), o = (fb_h - qr_n * sc) / 2;
        fb_fill(0, 0, fb_h, fb_h, 0xFFFF);
        for (int j = 0; j < qr_n; j++)
            for (int i = 0; i < qr_n; i++)
                if (qr_m[j * qr_n + i]) fb_fill(o + i * sc, o + j * sc, sc, sc, 0);
    } else fb_textn(F_SM, 6, 6, fb_h, "libqrencode4 missing", C_RED, bg);
    fb_textn(F_SM, tx, y, fb_w, "Web clipboard", C_ACC, bg);
    y += 16;
    char line[64];
    for (int i = 0, len = strlen(qr_url); i < len; i += cpl, y += 12) {
        snprintf(line, sizeof line, "%.*s", cpl, qr_url + i);
        fb_textn(F_SM, tx, y, fb_w, line, C_FG, bg);
    }
    static const char *const hint[] = { "Scan with a phone on", "the same Wi-Fi.", "Shared with zeroterm.", "",
                                        "Esc: close (stays on)", "X: stop web server" };
    y = fb_h - 6 * 12 - 2;
    for (int i = 0; i < 6; i++, y += 12) fb_textn(F_SM, tx, y, fb_w, hint[i], 0xAD75, bg);
}

/* ------------------------------------------------------------------ files: upload and drop
 * Headless Chromium has no file dialog. We intercept it (Page.fileChooserOpened)
 * and show our own file list; the chosen files go into the <input type=file>.
 * Without a waiting input, a file is dropped onto the page under the pointer,
 * like dragging it from a desktop. Files sent from the phone page land in
 * ~/Downloads and take the same two routes. */
static struct { int active, node, multiple; char sess[48]; } fc;    /* the page waits for a file */
struct fent { char *name; long long size; int dir, mark; };
static struct fent *fp;
static int fp_n, fp_drop, fp_hidden;
static char fp_dir[1024];

static void fp_clear(void)
{
    for (int i = 0; i < fp_n; i++) free(fp[i].name);
    free(fp); fp = NULL; fp_n = 0;
}

static int fp_cmp(const void *a, const void *b)
{
    const struct fent *x = a, *y = b;
    if (x->dir != y->dir) return y->dir - x->dir;
    return strcasecmp(x->name, y->name);
}

static void fp_label(int i, char *out, int n)
{
    snprintf(out, n, "%s%s%s", fp[i].mark ? "* " : "", fp[i].name, fp[i].dir ? "/" : "");
}

static int fp_act(int idx, struct keyev k);
static void fp_load(const char *dir, const char *focus)
{
    char d0[1024];
    snprintf(d0, sizeof d0, "%s", dir);         /* dir may point into fp_dir */
    DIR *d = opendir(d0);
    if (!d) {
        const char *home = getenv("HOME");
        ui_toast("Cannot open %s", d0);
        if (home && strcmp(d0, home)) fp_load(home, NULL);
        return;
    }
    fp_clear();
    snprintf(fp_dir, sizeof fp_dir, "%s", d0);
    int cap = 0;
    struct dirent *e = NULL;
    for (int first = 1; first || (e = readdir(d)); first = 0) {
        const char *name = "..";
        struct stat st = { .st_mode = S_IFDIR };
        if (first) { if (!strcmp(d0, "/")) continue; }
        else {
            name = e->d_name;
            if (!strcmp(name, ".") || !strcmp(name, "..") || (*name == '.' && !fp_hidden)) continue;
            char p[2048];
            snprintf(p, sizeof p, "%s/%s", strcmp(d0, "/") ? d0 : "", name);
            if (stat(p, &st) < 0 || !(S_ISDIR(st.st_mode) || S_ISREG(st.st_mode))) continue;
        }
        if (fp_n == cap) {
            cap = cap ? cap * 2 : 64;
            struct fent *nf = realloc(fp, cap * sizeof *fp);
            if (!nf) break;
            fp = nf;
        }
        fp[fp_n++] = (struct fent){ xstrdup(name), S_ISDIR(st.st_mode) ? 0 : st.st_size, S_ISDIR(st.st_mode), 0 };
        if (fp_n >= 3000) break;
    }
    closedir(d);
    int up = fp_n && !strcmp(fp[0].name, "..");
    qsort(fp + up, fp_n - up, sizeof *fp, fp_cmp);

    char title[96], shown[1024];
    const char *home = getenv("HOME");
    int hl = home ? strlen(home) : 0;
    if (hl > 1 && !strncmp(d0, home, hl) && (!d0[hl] || d0[hl] == '/')) snprintf(shown, sizeof shown, "~%s", d0 + hl);
    else snprintf(shown, sizeof shown, "%s", d0);
    snprintf(title, sizeof title, "%s %.80s", fp_drop ? "Drop on page:" : fc.multiple ? "Upload files:" : "Upload file:", shown);
    list_open(title, fp_n, fp_act, "Enter pick  Space mark  Bksp up  . hidden  Q from phone  Esc");
    for (int i = 0; i < fp_n; i++) {
        char lab[600], r[24] = "";
        fp_label(i, lab, sizeof lab);
        long long s = fp[i].size;
        if (!fp[i].dir) {
            if (s < 1024) snprintf(r, sizeof r, "%lld B", s);
            else if (s < 1024 * 1024) snprintf(r, sizeof r, "%lld K", s / 1024);
            else snprintf(r, sizeof r, "%.1f M", s / 1048576.0);
        }
        list_add(lab, r);
        if (focus && !strcmp(fp[i].name, focus)) L.sel = i;
    }
    if (L.sel >= list_rows()) L.top = L.sel - list_rows() / 2;
}

static void files_open(void)
{
    if (!S()) { ui_toast("No page"); return; }
    fp_drop = !fc.active;
    fp_load(*fp_dir ? fp_dir : dldir, NULL);
    if (fp_drop && mode == MODE_LIST) ui_toast("Pick a file to drop where the pointer is");
}

/* files picked here or uploaded from the phone: 1 = attached to the waiting
 * input, 2 = dropped onto the page, 0 = nothing to do (kept in ~/Downloads) */
static int files_apply(int drop, const char *const *paths, int n)
{
    if (n <= 0 || (!drop && !fc.active) || (drop && !S())) return 0;
    if (!drop && !fc.multiple) n = 1;
    size_t cap = 16;
    for (int i = 0; i < n; i++) cap += strlen(paths[i]) * 6 + 4;
    char *arr = malloc(cap);
    if (!arr) return 0;
    int len = 0;
    for (int i = 0; i < n; i++) {
        if (i) arr[len++] = ',';
        len = js_esc(arr, len, cap, paths[i]);
    }
    arr[len] = 0;
    const char *base = strrchr(paths[0], '/');
    base = base ? base + 1 : paths[0];
    int r;
    if (!drop) {
        cdp_call(fc.sess, NULL, 0, "DOM.setFileInputFiles", "\"files\":[%s],\"backendNodeId\":%d", arr, fc.node);
        fc.active = 0;
        r = 1;
        if (n > 1) ui_toast("Attached %d files", n); else ui_toast("Attached %s", base);
    } else {
        static const char *const steps[] = { "dragEnter", "dragOver", "drop" };
        for (int i = 0; i < 3; i++)
            cdp_call(S(), NULL, 0, "Input.dispatchDragEvent",
                     "\"type\":\"%s\",\"x\":%.1f,\"y\":%.1f,\"data\":{\"items\":[],\"files\":[%s],\"dragOperationsMask\":1}",
                     steps[i], cssx(cx), cssy(cy), arr);
        r = 2;
        if (n > 1) ui_toast("Dropped %d files on the page", n); else ui_toast("Dropped %s on the page", base);
    }
    free(arr);
    return r;
}

int http_files(int drop, const char *const *paths, int n) { return files_apply(drop, paths, n); }
int http_chooser(void) { return fc.active; }

static int fp_act(int idx, struct keyev k)
{
    int c = k.key;
    char path[2048];
    if (c == '.') { fp_hidden = !fp_hidden; fp_load(fp_dir, NULL); return 0; }
    if (c == '~') { const char *h = getenv("HOME"); if (h) fp_load(h, NULL); return 0; }
    if (c == 'q' || c == 'Q') { fp_clear(); mode = MODE_NAV; qr_show(); return 1; }
    if (c == 127 || c == '\b' || c == 'h' || c == K_LEFT) {
        if (!strcmp(fp_dir, "/")) return 0;
        char *sl = strrchr(fp_dir, '/'), base[256];
        snprintf(base, sizeof base, "%s", sl ? sl + 1 : "");
        snprintf(path, sizeof path, "%.*s", sl && sl != fp_dir ? (int)(sl - fp_dir) : 1, fp_dir);
        fp_load(path, base);
        return 0;
    }
    if (idx >= fp_n) return 0;
    if (c == ' ' && !fp[idx].dir) {
        fp[idx].mark = !fp[idx].mark;
        char lab[600];
        fp_label(idx, lab, sizeof lab);
        free(L.items[idx]);
        L.items[idx] = xstrdup(lab);
        if (L.sel < L.n - 1) L.sel++;
        return 0;
    }
    if (c != '\r' && c != 'l' && c != K_RIGHT) return 0;
    if (fp[idx].dir) {
        if (!strcmp(fp[idx].name, "..")) { struct keyev b = { 127, 0 }; return fp_act(idx, b); }
        snprintf(path, sizeof path, "%s/%s", strcmp(fp_dir, "/") ? fp_dir : "", fp[idx].name);
        fp_load(path, NULL);
        return 0;
    }
    if (c != '\r') return 0;
    char *paths[32];
    int n = 0;
    for (int i = 0; i < fp_n && n < 32; i++)
        if (fp[i].mark && asprintf(&paths[n], "%s/%s", fp_dir, fp[i].name) > 0) n++;
    if (!n && asprintf(&paths[0], "%s/%s", fp_dir, fp[idx].name) > 0) n = 1;
    int drop = fp_drop;
    fp_clear();
    mode = MODE_NAV;
    files_apply(drop, (const char *const *)paths, n);
    for (int i = 0; i < n; i++) free(paths[i]);
    return 1;
}

/* ------------------------------------------------------------------ drag and drop
 * Alt+D holds the left button down where the pointer is; moving the pointer
 * drags (sliders, maps, sortable lists, ...), Enter releases it. Native HTML5
 * drags are intercepted by Chromium (Input.dragIntercepted) and replayed with
 * drag events, because headless Chromium has no OS drag loop. */
static struct { int x0, y0; char *data; } drag;

static void drag_mouse(const char *type, int x, int y)
{
    if (!S()) return;
    int moved = !strcmp(type, "mouseMoved"), rel = !strcmp(type, "mouseReleased");
    cdp_call(S(), NULL, 0, "Input.dispatchMouseEvent",
             "\"type\":\"%s\",\"x\":%.1f,\"y\":%.1f,\"button\":\"left\",\"buttons\":%d,\"clickCount\":%d,\"pointerType\":\"mouse\"",
             type, cssx(x), cssy(y), rel ? 0 : 1, moved ? 0 : 1);
}

static void drag_event(const char *type)
{
    if (S() && drag.data)
        cdp_call(S(), NULL, 0, "Input.dispatchDragEvent", "\"type\":\"%s\",\"x\":%.1f,\"y\":%.1f,\"data\":%s",
                 type, cssx(cx), cssy(cy), drag.data);
}

static void drag_start(void)
{
    if (!S()) { ui_toast("No page"); return; }
    free(drag.data); drag.data = NULL;
    drag.x0 = cx; drag.y0 = cy;
    mode = MODE_DRAG;
    cdp_call(S(), NULL, 0, "Input.setInterceptDrags", "\"enabled\":true");
    drag_mouse("mouseMoved", cx, cy);
    drag_mouse("mousePressed", cx, cy);
    ui_toast("DRAG: move the pointer, Enter drop, Esc cancel");
    dirty = 1;
}

static void drag_move(void)
{
    if (drag.data) drag_event("dragOver");
    else drag_mouse("mouseMoved", cx, cy);
}

static void drag_intercepted(const char *p)
{
    const char *d = js_get(p, "data");
    if (!d || mode != MODE_DRAG) return;
    free(drag.data);
    drag.data = strndup(d, js_skip(d) - d);
    drag_event("dragEnter");
    drag_event("dragOver");
    dirty = 1;
}

static void drag_end(int drop)
{
    if (drag.data) {
        if (drop) { drag_event("dragOver"); drag_event("drop"); } else drag_event("dragCancel");
        drag_mouse("mouseReleased", cx, cy);
    } else if (drop) {
        drag_mouse("mouseMoved", cx, cy);
        drag_mouse("mouseReleased", cx, cy);
    } else {                                    /* put it back where it was picked up */
        drag_mouse("mouseMoved", drag.x0, drag.y0);
        drag_mouse("mouseReleased", drag.x0, drag.y0);
    }
    free(drag.data); drag.data = NULL;
    mode = MODE_NAV;
    ui_toast(drop ? "Dropped" : "Drag cancelled");
    dirty = 1;
}

/* ------------------------------------------------------------------ menus */
static int tabs_act(int idx, struct keyev k);
static void tabs_show(void)
{
    list_open("Tabs", ntabs, tabs_act, "Enter open  W close  N new  D duplicate  Sh+F/X move");
    for (int i = 0; i < ntabs; i++) {
        char host[80], lab[400];
        host_of(tabs[i].url, host, sizeof host);
        snprintf(lab, sizeof lab, "%d %s", i + 1, *tabs[i].title ? tabs[i].title : *host ? host : "(blank)");
        list_add(lab, tabs[i].live ? (i == cur ? "*live" : "live") : tabs[i].crashed ? "crash" : "zz");
    }
    L.sel = cur;
    L.top = cur > 6 ? cur - 6 : 0;
}

static int tabs_act(int idx, struct keyev k)
{
    int c = k.key;
    if (c == '\r') { tab_activate(idx); return 1; }
    if (c == 'w' || c == K_DEL || c == 127 || c == 'x' + 0x100) {
        tab_close(idx);
        int sel = idx < ntabs ? idx : ntabs - 1;
        tabs_show();
        L.sel = sel;
        return 0;
    }
    if (c == 'n') { mode = MODE_NAV; url_open(1); return 1; }
    if (c == 'd') { tab_activate(idx); tab_dup(); return 1; }
    if (c == 'F' || c == 'X') {
        int j = tab_move(idx, c == 'F' ? -1 : 1);
        tabs_show();
        L.sel = j;
        return 0;
    }
    return 0;
}

static int hist_act(int idx, struct keyev k)
{
    if (k.key != '\r') return 0;
    int i = nhist - 1 - idx;
    if (i >= 0) { if (k.mods & M_SHIFT) tab_new(hist_url[i], 1); else navigate(hist_url[i]); }
    return 1;
}

static void history_show(void)
{
    list_open("History", nhist, hist_act, "Enter open  Shift+Enter new tab  Esc back");
    for (int i = nhist - 1; i >= 0; i--) {
        char host[80];
        host_of(hist_url[i], host, sizeof host);
        list_add(*hist_title[i] ? hist_title[i] : hist_url[i], host);
    }
}

static int bm_act(int idx, struct keyev k);
static void bookmarks_show(void)
{
    list_open("Bookmarks", nbm, bm_act, "Enter open  Shift+Enter new tab  W/Del delete  Esc");
    for (int i = 0; i < nbm; i++) {
        char host[80];
        host_of(bm_url[i], host, sizeof host);
        list_add(*bm_title[i] ? bm_title[i] : bm_url[i], host);
    }
}

static int bm_act(int idx, struct keyev k)
{
    if (idx >= nbm) return 0;
    if (k.key == '\r') { if (k.mods & M_SHIFT) tab_new(bm_url[idx], 1); else navigate(bm_url[idx]); return 1; }
    if (k.key == 'w' || k.key == K_DEL || k.key == 127) {
        free(bm_url[idx]); free(bm_title[idx]);
        memmove(bm_url + idx, bm_url + idx + 1, (nbm - idx - 1) * sizeof(char *));
        memmove(bm_title + idx, bm_title + idx + 1, (nbm - idx - 1) * sizeof(char *));
        nbm--;
        bm_save();
        bookmarks_show();
        L.sel = idx < nbm ? idx : nbm - 1;
        if (L.sel < 0) L.sel = 0;
    }
    return 0;
}

static void bookmark_toggle(void)
{
    struct tab *t = T();
    if (!t || skip_history(t->url)) return;
    for (int i = 0; i < nbm; i++)
        if (!strcmp(bm_url[i], t->url)) {
            free(bm_url[i]); free(bm_title[i]);
            memmove(bm_url + i, bm_url + i + 1, (nbm - i - 1) * sizeof(char *));
            memmove(bm_title + i, bm_title + i + 1, (nbm - i - 1) * sizeof(char *));
            nbm--; bm_save(); ui_toast("Bookmark removed");
            return;
        }
    if (nbm >= BMMAX) return;
    bm_url[nbm] = xstrdup(t->url); bm_title[nbm] = xstrdup(t->title); nbm++;
    bm_save();
    ui_toast("Bookmarked");
}

static void set_zoom(int z)
{
    if (z < 0) z = 0;
    if (z >= NZOOM) z = NZOOM - 1;
    zoom_i = z;
    apply_metrics(T());
    settings_save();
    ui_toast("Page width %dpx (%d%%)", css_w(), (int)(scale() * 100 + 0.5));
}

static void toggle_fullscreen(void)
{
    fullscreen = !fullscreen;
    if (cy < page_y()) cy = page_y();
    for (int i = 0; i < ntabs; i++) apply_metrics(&tabs[i]);
    settings_save();
    page_have = 0;
    dirty = 1;
}

static void toggle_keybar(void)
{
    keybar = !keybar;
    if (cy > page_y() + page_h() - 1) cy = page_y() + page_h() - 1;
    for (int i = 0; i < ntabs; i++) apply_metrics(&tabs[i]);
    settings_save();
    page_have = 0;
    dirty = 1;
}

static void toggle_desktop(void)
{
    struct tab *t = T();
    if (!t) return;
    t->desktop = !t->desktop;
    apply_metrics(t);
    if (t->live) cdp_call(t->sess, NULL, 0, "Page.reload", "");
    ui_toast(t->desktop ? "Desktop site" : "Mobile site");
}

static void toggle_js(void)
{
    struct tab *t = T();
    if (!t) return;
    t->nojs = !t->nojs;
    apply_metrics(t);
    if (t->live) cdp_call(t->sess, NULL, 0, "Page.reload", "");
    ui_toast(t->nojs ? "JavaScript off for this tab" : "JavaScript on");
}

static void play_video(void)
{
    struct tab *t = T();
    if (!t) return;
    if (S()) eval(S(), NULL, 0, "document.querySelectorAll('video,audio').forEach(function(v){v.pause()})");
    video_open(t->url, NULL, t->title);
}

static void go_back(int fwd) { if (S()) eval(S(), NULL, 0, fwd ? "history.forward()" : "history.back()"); }
static void reload(int hard) { if (S()) cdp_call(S(), NULL, 0, "Page.reload", "\"ignoreCache\":%s", hard ? "true" : "false"); else if (T()) { T()->crashed = 0; tab_wake(T()); } }

static void show_help(void);
static void quit_app(void) { quit = 1; }
static void reopen_closed(void) { if (nclosed) tab_new(closed_urls[--nclosed], 1); else ui_toast("No closed tabs"); }
static void cycle_live(void) { max_live = max_live % 4 + 1; settings_save(); enforce_live_limit(); ui_toast("Live tabs kept in RAM: %d", max_live); }
static void toggle_autovideo(void) { auto_video = !auto_video; settings_save(); ui_toast(auto_video ? "YouTube opens in native player" : "YouTube plays in page"); }
static void set_home(void) { struct tab *t = T(); if (t) { snprintf(home_url, sizeof home_url, "%s", t->url); settings_save(); ui_toast("Home page set"); } }
static void go_home(void) { navigate(*home_url ? home_url : "https://www.bing.com"); }
static void cycle_search(void)
{
    static const char *const eng[][2] = {
        {"Bing", "https://www.bing.com/search?q="}, {"Google", "https://www.google.com/search?q="},
        {"DuckDuckGo Lite", "https://lite.duckduckgo.com/lite/?q="}, {"Startpage", "https://www.startpage.com/do/search?q="},
    };
    int n = sizeof eng / sizeof eng[0], i = 0;
    for (; i < n; i++) if (!strcmp(search_url, eng[i][1])) break;
    i = (i + 1) % n;
    snprintf(search_url, sizeof search_url, "%s", eng[i][1]);
    settings_save();
    ui_toast("Search: %s", eng[i][0]);
}
static void find_open(void) { mode = MODE_FIND; line_set(&find_line, find_line.s); dirty = 1; }
static void clear_data(void)
{
    cdp_call(NULL, NULL, 0, "Storage.clearDataForOrigin", "\"origin\":\"*\",\"storageTypes\":\"cache_storage,service_workers\"");
    if (S()) { cdp_call(S(), NULL, 0, "Network.clearBrowserCache", ""); }
    free_memory(1);
    ui_toast("Caches cleared");
}
static void mem_now(void) { free_memory(1); ui_toast("Freed memory: %d MB available", mem_avail_mb()); }
static void zoom_in(void) { set_zoom(zoom_i - 1); }
static void zoom_reset(void) { set_zoom(ZOOM_DEFAULT); }
static void zoom_out(void) { set_zoom(zoom_i + 1); }
static void url_cur(void) { url_open(0); }
static void url_new(void) { url_open(1); }
static void back0(void) { go_back(0); }
static void fwd1(void) { go_back(1); }
static void reload0(void) { reload(0); }
static void closecur(void) { tab_close(cur); }
static void hints0(void) { hints_start(0); }
static void next_tab(void) { if (ntabs > 1) tab_activate((cur + 1) % ntabs); else ui_toast("Only one tab"); }
static void prev_tab(void) { if (ntabs > 1) tab_activate((cur + ntabs - 1) % ntabs); else ui_toast("Only one tab"); }
static void tab_left(void) { tab_move(cur, -1); }
static void tab_right(void) { tab_move(cur, 1); }
static void sel_start(void);

static void ime_toggle(void);
static void ime_method(void);
static const struct { const char *label, *key; void (*fn)(void); } menu[] = {
    {"Open URL / search", "O", url_cur}, {"Back", "Bksp", back0}, {"Forward", "Sh+Bksp", fwd1}, {"Reload", "R", reload0},
    {"Click a link by letters", "Tab / G", hints0}, {"Find in page", "S", find_open},
    {"New tab", "T", url_new}, {"Tabs", "E", tabs_show}, {"Next tab", "N", next_tab}, {"Previous tab", "P", prev_tab},
    {"Duplicate tab", "", tab_dup}, {"Move tab left", "", tab_left}, {"Move tab right", "", tab_right},
    {"Close tab", "W", closecur}, {"Close other tabs", "", tab_close_others}, {"Reopen closed tab", "Sh+U", reopen_closed},
    {"Drag and drop (hold, move, drop)", "Alt+D", drag_start}, {"Upload file / drop file on page", "Alt+U", files_open},
    {"Select text (mark + copy)", "V", sel_start}, {"Copy selected text", "Ctrl+C", copy_selection},
    {"Copy link under pointer", "", copy_link}, {"Copy page URL", "", copy_url},
    {"Vietnamese input on/off", "Alt+Z", ime_toggle}, {"Telex / VNI", "Alt+K", ime_method},
    {"Paste into text field", "Ctrl+V", paste_clip}, {"Clipboard history", "Alt+C", clips_show},
    {"Web clipboard (QR for phone)", "Alt+Q", qr_show}, {"Stop web clipboard", "", web_stop},
    {"Play video in native player", "Y", play_video},
    {"Bookmark this page", "B", bookmark_toggle}, {"Bookmarks", "Sh+B", bookmarks_show}, {"History", "U", history_show},
    {"Zoom in (bigger text)", "=", zoom_in}, {"Zoom out (more page)", "-", zoom_out}, {"Reset zoom", "Ctrl+0", zoom_reset},
    {"Full screen on/off", "A", toggle_fullscreen}, {"Key help bar at bottom", "", toggle_keybar}, {"Desktop / mobile site", "D", toggle_desktop},
    {"JavaScript on/off (tab)", "J off", toggle_js}, {"YouTube native player on/off", "", toggle_autovideo},
    {"Live tabs kept in RAM", "", cycle_live}, {"Search engine", "", cycle_search}, {"Free memory now", "", mem_now}, {"Clear caches", "", clear_data},
    {"Go home", "H", go_home}, {"Set this page as home", "", set_home},
    {"Keyboard help", "?", show_help}, {"Quit", "Q", quit_app},
};
#define NMENU (int)(sizeof menu / sizeof menu[0])

static int menu_act(int idx, struct keyev k)
{
    if (k.key != '\r' && k.key != ' ') return 0;
    mode = MODE_NAV;
    menu[idx].fn();
    return mode != MODE_LIST;
}

static void menu_show(void)
{
    char title[96];
    list_open("", NMENU, menu_act, NULL);
    snprintf(title, sizeof title, "zerobrowser %s   %d MB free", ZB_VERSION, mem_avail_mb());
    snprintf(L.title, sizeof L.title, "%s", title);
    for (int i = 0; i < NMENU; i++) {
        char r[32];
        if (menu[i].fn == cycle_live) snprintf(r, sizeof r, "%d", max_live);
        else if (menu[i].fn == cycle_search) snprintf(r, sizeof r, "%s", strstr(search_url, "duckduckgo") ? "DDG" : strstr(search_url, "google") ? "Google" : strstr(search_url, "bing") ? "Bing" : "Other");
        else if (menu[i].fn == toggle_autovideo) snprintf(r, sizeof r, "%s", auto_video ? "On" : "Off");
        else if (menu[i].fn == ime_toggle) snprintf(r, sizeof r, "%s  Alt+Z", ime_on ? "On" : "Off");
        else if (menu[i].fn == ime_method) snprintf(r, sizeof r, "%s  Alt+K", ime.method == VN_VNI ? "VNI" : "Telex");
        else if (menu[i].fn == toggle_keybar) snprintf(r, sizeof r, "%s", keybar ? "On" : "Off");
        else if (menu[i].fn == toggle_fullscreen) snprintf(r, sizeof r, "%s  A", fullscreen ? "On" : "Off");
        else if (menu[i].fn == qr_show) snprintf(r, sizeof r, "%sAlt+Q", http_running() ? "On  " : "");
        else if (menu[i].fn == zoom_reset) snprintf(r, sizeof r, "%d%%  Ctrl+0", (int)(scale() * 100 + 0.5));
        else snprintf(r, sizeof r, "%s", menu[i].key);
        list_add(menu[i].label, r);
    }
}

static const char *const help_lines[] = {
    "-- Pointer (like a mouse) --",
    "F X Z C        move pointer (also Fn+arrows)",
    "Shift+F/X/Z/C  move fast",
    "Enter          click     Shift+Enter: link in new tab",
    "I              click + type into the field",
    "Esc            stop typing / close / stop loading",
    "Alt+D          drag: hold, move pointer, Enter drop",
    "Alt+U          upload a file / drop a file on page",
    "-- Scroll --",
    "J K            scroll down / up",
    "H L            scroll left / right",
    "Space Sh+Space page down / up (also Fn+L/M)",
    "Fn+K Fn+N      top / bottom",
    "pointer at edge keeps scrolling",
    "-- Links --",
    "Tab or G       letter hints: type letters to click",
    "Shift+G        hints, open link in new tab",
    "-- Pages & tabs --",
    "O  open URL / search   T  new tab",
    "Bksp back   Shift+Bksp forward   R reload",
    "E  tab list   N/P next/prev tab   1-9 tab #",
    "W  close tab  Shift+U reopen closed tab",
    "Tab list: D duplicate, Shift+F/X move tab",
    "B  bookmark   Shift+B bookmarks   U history",
    "S  find in page (Enter next, Shift+Enter prev)",
    "= / -  zoom in / out  Ctrl+0 reset  A full screen",
    "D  desktop/mobile site  Y  play video natively",
    "M or Fn+H  menu         Q  quit",
    "-- Select, copy, paste --",
    "V  select mode: move pointer, V/Space mark,",
    "   move to extend, W word, P paragraph, A all,",
    "   Enter copy (no mark: text under pointer)",
    "Ctrl+C copy selection   Ctrl+V / Alt+V paste",
    "Alt+C clipboard history (Enter paste, O open)",
    "Alt+Q web clipboard: QR for your phone",
    "      (send text and files from the phone)",
    "Ctrl+V also pastes in the URL and find bars",
    "-- Vietnamese typing --",
    "Alt+Z on/off   Alt+K Telex / VNI (pill VN/VNI)",
    "Telex: aa ee oo aw ow uw dd, s f r x j tones",
    "VNI: 6 ^  7 horn  8 breve  9 d, 1-5 tones",
    "-- Video player --",
    "Space pause  Z/C -10s/+10s  F/X +-60s  Esc exit",
};

static void show_help(void)
{
    int n = sizeof help_lines / sizeof help_lines[0];
    list_open("Keys", n, NULL, "Esc back");
    for (int i = 0; i < n; i++) list_add(help_lines[i], "");
}

/* ------------------------------------------------------------------ keys to the page */
static void page_key(struct keyev k)
{
    const char *s = S();
    if (!s) return;
    int c = k.key, mods = 0;
    if (k.mods & M_ALT) mods |= 1;
    if (k.mods & M_CTRL) mods |= 2;
    if (k.mods & M_SHIFT) mods |= 8;
    const char *key = NULL, *code = NULL, *text = NULL;
    int vk = 0;
    char kb[16] = "", cb[16] = "", tb[16] = "";
    switch (c) {
    case '\r': key = "Enter"; code = "Enter"; vk = 13; text = "\\r"; break;
    case 127: case '\b': key = "Backspace"; code = "Backspace"; vk = 8; break;
    case '\t': key = "Tab"; code = "Tab"; vk = 9; break;
    case K_UP: key = "ArrowUp"; code = key; vk = 38; break;
    case K_DOWN: key = "ArrowDown"; code = key; vk = 40; break;
    case K_LEFT: key = "ArrowLeft"; code = key; vk = 37; break;
    case K_RIGHT: key = "ArrowRight"; code = key; vk = 39; break;
    case K_HOME: key = "Home"; code = key; vk = 36; break;
    case K_END: key = "End"; code = key; vk = 35; break;
    case K_PGUP: key = "PageUp"; code = key; vk = 33; break;
    case K_PGDN: key = "PageDown"; code = key; vk = 34; break;
    case K_DEL: key = "Delete"; code = key; vk = 46; break;
    case K_INS: key = "Insert"; code = key; vk = 45; break;
    default:
        if (c >= K_F1 && c <= K_F12) { snprintf(kb, sizeof kb, "F%d", c - K_F1 + 1); key = code = kb; vk = 112 + c - K_F1; break; }
        if (c < 0x20 || c >= 0x10000) return;
        {
            char u[5] = {0};
            if (c < 0x80) u[0] = c;
            else if (c < 0x800) { u[0] = 0xC0 | c >> 6; u[1] = 0x80 | (c & 63); }
            else { u[0] = 0xE0 | c >> 12; u[1] = 0x80 | (c >> 6 & 63); u[2] = 0x80 | (c & 63); }
            char esc[16];
            js_esc(esc, 0, sizeof esc, u);
            esc[strlen(esc) - 1] = 0;
            snprintf(kb, sizeof kb, "%s", esc + 1);
            key = kb;
            if (isalpha(c)) { snprintf(cb, sizeof cb, "Key%c", toupper(c)); vk = toupper(c); }
            else if (isdigit(c)) { snprintf(cb, sizeof cb, "Digit%c", c); vk = c; }
            else if (c == ' ') { snprintf(cb, sizeof cb, "Space"); vk = 32; }
            code = *cb ? cb : "";
            if (!(mods & 3)) { snprintf(tb, sizeof tb, "%s", kb); text = tb; }
        }
    }
    const char *cmd = "";
    if ((mods & 2) && c < 0x80) {
        switch (tolower(c)) {
        case 'a': cmd = ",\"commands\":[\"selectAll\"]"; break;
        case 'c': cmd = ",\"commands\":[\"copy\"]"; break;
        case 'x': cmd = ",\"commands\":[\"cut\"]"; break;
        case 'v': cmd = ",\"commands\":[\"paste\"]"; break;
        case 'z': cmd = ",\"commands\":[\"undo\"]"; break;
        case 'y': cmd = ",\"commands\":[\"redo\"]"; break;
        }
    }
    if (text)
        cdp_call(s, NULL, 0, "Input.dispatchKeyEvent",
                 "\"type\":\"keyDown\",\"key\":\"%s\",\"code\":\"%s\",\"windowsVirtualKeyCode\":%d,\"modifiers\":%d,\"text\":\"%s\",\"unmodifiedText\":\"%s\"",
                 key, code, vk, mods, text, text);
    else
        cdp_call(s, NULL, 0, "Input.dispatchKeyEvent",
                 "\"type\":\"rawKeyDown\",\"key\":\"%s\",\"code\":\"%s\",\"windowsVirtualKeyCode\":%d,\"modifiers\":%d%s",
                 key, code, vk, mods, cmd);
    cdp_call(s, NULL, 0, "Input.dispatchKeyEvent",
             "\"type\":\"keyUp\",\"key\":\"%s\",\"code\":\"%s\",\"windowsVirtualKeyCode\":%d,\"modifiers\":%d", key, code, vk, mods);
}

/* Vietnamese input in a page field: Backspace key events, then Input.insertText */
static void page_type(struct keyev k)
{
    char out[4 * VN_MAX], b[sizeof out * 6 + 4];
    int bs;
    if (ime_on && !input_vnimed() && S() && !(k.mods & (M_CTRL | M_ALT)) && k.key < 0x10000 && vn_key(&ime, k.key, &bs, out, sizeof out)) {
        while (bs-- > 0) page_key((struct keyev){ 127, 0 });
        if (*out) {
            js_esc(b, 0, sizeof b, out);
            cdp_call(S(), NULL, 0, "Input.insertText", "\"text\":%s", b);
        }
        return;
    }
    vn_reset(&ime);
    page_key(k);
}

/* Alt+Z turns Vietnamese input on/off, Alt+K switches Telex <-> VNI (and turns it on) */
static void ime_switch(int method)
{
    vn_reset(&ime);
    if (method) { ime.method = ime.method == VN_VNI ? VN_TELEX : VN_VNI; ime_on = 1; }
    else ime_on = !ime_on;
    settings_save();
    if (ime_on) ui_toast("Vietnamese: %s", ime.method == VN_VNI ? "VNI" : "Telex");
    else ui_toast("Vietnamese off");
    dirty = 1;
}
static void ime_toggle(void) { ime_switch(0); }
static void ime_method(void) { ime_switch(1); }

/* ------------------------------------------------------------------ navigation mode keys */
static long last_dir_ms;
static int dir_count, last_dir;

static void move_cursor(int dx, int dy, int fast)
{
    long now = now_ms();
    int dir = dx > 0 ? 1 : dx < 0 ? 2 : dy > 0 ? 3 : 4;
    if (dir == last_dir && now - last_dir_ms < 160) dir_count++; else dir_count = 0;
    last_dir = dir; last_dir_ms = now;
    int step = fast ? 22 : 3 + (dir_count > 12 ? 12 : dir_count);
    int nx = cx + dx * step, ny = cy + dy * step;
    int top = page_y(), bot = page_y() + page_h() - 1;
    /* pushing against an edge scrolls the page */
    double sc = 1 / scale();
    if (ny < top) { wheel(0, -(top - ny + 10) * 2 * sc); ny = top; }
    if (ny > bot) { wheel(0, (ny - bot + 10) * 2 * sc); ny = bot; }
    if (nx < 0) { wheel(-(-nx + 10) * 2 * sc, 0); nx = 0; }
    if (nx > fb_w - 1) { wheel((nx - fb_w + 11) * 2 * sc, 0); nx = fb_w - 1; }
    cx = nx; cy = ny;
    move_pending = 1;
    dirty = 1;
}

/* ------------------------------------------------------------------ select text
 * The pointer becomes a text cursor. V marks where the selection starts, moving
 * the pointer extends it (the page draws the highlight), Enter copies. */
static int sel_mark;

static void sel_start(void)
{
    if (!S()) return;
    mode = MODE_SELECT; sel_mark = 0;
    eval(S(), NULL, 0, "getSelection().removeAllRanges()");
    ui_toast("SELECT: V mark start, move, Enter copy");
    dirty = 1;
}

static void sel_set_anchor(void)
{
    evalf(S(), NULL, 0, "(function(x,y){" JS_VV JS_CARET "var p=P(x,y);window.__zbA=p;"
          "if(p)getSelection().setBaseAndExtent(p[0],p[1],p[0],p[1]);})(%.1f,%.1f)", cssx(cx), cssy(cy));
    sel_mark = 1;
}

static void sel_extend(void)
{
    if (mode != MODE_SELECT || !sel_mark || !S()) return;
    evalf(S(), NULL, 0, "(function(x,y){" JS_VV JS_CARET "var a=window.__zbA,p=P(x,y);"
          "if(a&&p)try{getSelection().setBaseAndExtent(a[0],a[1],p[0],p[1])}catch(e){}})(%.1f,%.1f)", cssx(cx), cssy(cy));
}

/* select the word / paragraph under the pointer; later moves extend from its start */
static void sel_unit(const char *unit)
{
    evalf(S(), NULL, 0, "(function(x,y,u){" JS_VV JS_CARET "var p=P(x,y);if(!p)return;var s=getSelection();"
          "s.setBaseAndExtent(p[0],p[1],p[0],p[1]);s.modify('move','backward',u=='word'?'word':'paragraphboundary');"
          "s.modify('extend','forward',u=='word'?'word':'paragraphboundary');window.__zbA=[s.anchorNode,s.anchorOffset];})(%.1f,%.1f,'%s')",
          cssx(cx), cssy(cy), unit);
    sel_mark = 1;
}

static void sel_copy(void)
{
    /* nothing selected: copy the text block under the pointer */
    evalf(S(), on_copy, 0, "(function(x,y){var t=String(getSelection());if(t.trim())return t;" JS_VV
          "var e=document.elementFromPoint(x,y);"
          "while(e&&e.parentElement&&getComputedStyle(e).display.indexOf('inline')==0)e=e.parentElement;"
          "return e?(e.innerText||e.textContent||'').trim():''})(%.1f,%.1f)", cssx(cx), cssy(cy));
    mode = MODE_NAV;
    dirty = 1;
}

static void sel_key(struct keyev k)
{
    int c = k.key, sh = k.mods & M_SHIFT;
    double ph = page_h() / scale();
    if (c >= 'A' && c <= 'Z') { c += 32; sh = 1; }
    if ((k.mods & M_CTRL) && c == 'c') { sel_copy(); return; }
    switch (c) {
    case 'f': case K_UP: move_cursor(0, -1, sh); break;
    case 'x': case K_DOWN: move_cursor(0, 1, sh); break;
    case 'z': case K_LEFT: move_cursor(-1, 0, sh); break;
    case 'c': case K_RIGHT: move_cursor(1, 0, sh); break;
    case 'j': wheel(0, ph * 0.25); move_pending = 1; break;
    case 'k': wheel(0, -ph * 0.25); move_pending = 1; break;
    case K_PGDN: wheel(0, ph * 0.85); move_pending = 1; break;
    case K_PGUP: wheel(0, -ph * 0.85); move_pending = 1; break;
    case 'v': case ' ':
        if (sel_mark) { sel_mark = 0; eval(S(), NULL, 0, "getSelection().removeAllRanges()"); ui_toast("Mark cleared"); }
        else { sel_set_anchor(); ui_toast("Marked - move to extend, Enter copy"); }
        break;
    case 'w': sel_unit("word"); break;
    case 'p': sel_unit("paragraph"); break;
    case 'a': eval(S(), NULL, 0, "getSelection().selectAllChildren(document.body)"); sel_mark = 0; break;
    case '\r': case 'y': sel_copy(); break;
    case 27: case 'q':
        eval(S(), NULL, 0, "getSelection().removeAllRanges()");
        mode = MODE_NAV;
        break;
    }
    dirty = 1;
}

static void drag_key(struct keyev k)
{
    int c = k.key, sh = k.mods & M_SHIFT;
    double ph = page_h() / scale();
    if (c >= 'A' && c <= 'Z') { c += 32; sh = 1; }
    switch (c) {
    case 'f': case K_UP: move_cursor(0, -1, sh); break;
    case 'x': case K_DOWN: move_cursor(0, 1, sh); break;
    case 'z': case K_LEFT: move_cursor(-1, 0, sh); break;
    case 'c': case K_RIGHT: move_cursor(1, 0, sh); break;
    case 'j': wheel(0, ph * 0.25); move_pending = 1; break;
    case 'k': wheel(0, -ph * 0.25); move_pending = 1; break;
    case '\r': case ' ': drag_end(1); break;
    case 27: case 'q': drag_end(0); break;
    }
    dirty = 1;
}

static void nav_key(struct keyev k)
{
    int c = k.key, sh = k.mods & M_SHIFT;
    struct tab *t = T();
    double ph = page_h() / scale();
    if (c >= 'A' && c <= 'Z') { c += 32; sh = 1; }
    if (k.mods & M_ALT) {
        if (c == 'q') qr_show();
        else if (c == 'v') paste_clip();
        else if (c == 'c') clips_show();
        else if (c == 'd') drag_start();
        else if (c == 'u') files_open();
        return;
    }
    if (k.mods & M_CTRL) {
        if (c == 'l') url_open(0);
        else if (c == 'c') copy_selection();
        else if (c == 'v') paste_clip();
        else if (c == '0') zoom_reset();
        else if (c == 't') url_open(1);
        else if (c == 'w') tab_close(cur);
        else if (c == 'r') reload(1);
        else if (c == 'f') find_open();
        else if (c == '\t') tab_activate((cur + (sh ? ntabs - 1 : 1)) % ntabs);
        else if (c == '=' || c == '+') zoom_in();
        else if (c == '-') zoom_out();
        return;
    }
    switch (c) {
    case 'f': case K_UP: move_cursor(0, -1, sh); break;
    case 'x': case K_DOWN: move_cursor(0, 1, sh); break;
    case 'z': case K_LEFT: move_cursor(-1, 0, sh); break;
    case 'c': case K_RIGHT: move_cursor(1, 0, sh); break;
    case '\r': do_click(sh, 0); break;
    case 'i': do_click(0, 1); break;
    case 'j': wheel(0, ph * 0.25); break;
    case 'k': wheel(0, -ph * 0.25); break;
    case 'h': if (sh) go_home(); else wheel(-fb_w / scale() * 0.3, 0); break;
    case 'l': wheel(fb_w / scale() * 0.3, 0); break;
    case ' ': wheel(0, (sh ? -1 : 1) * ph * 0.85); break;
    case K_PGDN: wheel(0, ph * 0.85); break;
    case K_PGUP: wheel(0, -ph * 0.85); break;
    case K_HOME: wheel(0, -1e6); if (S()) eval(S(), NULL, 0, "scrollTo(scrollX,0)"); break;
    case K_END: wheel(0, 1e6); break;
    case '\t': case 'g': hints_start(sh); break;
    case 'o': url_open(0); break;
    case 't': url_open(1); break;
    case 127: case '\b': go_back(sh); break;
    case 'r': reload(sh); break;
    case 27:
        if (clk.active) clk.active = 0;
        else if (t && t->loading && S()) { cdp_call(S(), NULL, 0, "Page.stopLoading", ""); t->loading = 0; ui_toast("Stopped"); }
        break;
    case 'e': tabs_show(); break;
    case 'n': if (ntabs > 1) tab_activate((cur + 1) % ntabs); break;
    case 'p': if (ntabs > 1) tab_activate((cur + ntabs - 1) % ntabs); break;
    case 'w': tab_close(cur); break;
    case 'u': if (sh) reopen_closed(); else history_show(); break;
    case 'b': if (sh) bookmarks_show(); else bookmark_toggle(); break;
    case 's': case '/': find_open(); break;
    case '=': case '+': zoom_in(); break;
    case '-': case '_': zoom_out(); break;
    case 'a': toggle_fullscreen(); break;
    case 'd': toggle_desktop(); break;
    case 'y': play_video(); break;
    case 'm': case K_HELP: menu_show(); break;
    case '?': show_help(); break;
    case 'q': quit = 1; break;
    case 'v': if (sh) toggle_js(); else sel_start(); break;
    default:
        if (c >= '1' && c <= '9' && c - '1' < ntabs) tab_activate(c - '1');
        else if (c == '0' && ntabs) tab_activate(ntabs - 1);
    }
}

static void handle_key(struct keyev k)
{
    static int last_mode = -1;
    if (k.key >= K_VNOFF && k.key <= K_VNVNI) {
        ext_ime = k.key - K_VNOFF;
        if (ext_ime) ui_toast("Vietnamese: %s", ext_ime == 2 ? "VNI" : "Telex");
        else ui_toast("Vietnamese off");
        dirty = 1;
        return;
    }
    if (video_active()) { video_key(k); return; }
    if (mode != last_mode) { vn_reset(&ime); last_mode = mode; }
    if ((k.mods & M_ALT) && !(k.mods & M_CTRL) && (k.key == 'z' || k.key == 'Z' || k.key == 'k' || k.key == 'K')) {
        if (!input_vnimed()) ime_switch(k.key == 'k' || k.key == 'K');     /* else vnimed owns them */
        return;
    }
    if (k.key == K_SHOT || k.key == K_BRUP || k.key == K_BRDN || k.key == K_VOLUP || k.key == K_VOLDN || k.key == K_MUTE)
        return;                                     /* handled by the system */
    switch (mode) {
    case MODE_NAV: nav_key(k); break;
    case MODE_INSERT:
        if (k.key == 27) { mode = MODE_NAV; dirty = 1; }
        else if (k.key == K_HELP) menu_show();
        else if ((k.mods & (M_CTRL | M_ALT)) && (k.key == 'v' || k.key == 'V')) paste_clip();
        else if ((k.mods & M_CTRL) && (k.key == 'c' || k.key == 'C')) copy_selection();
        else if ((k.mods & M_CTRL) && (k.key == 'x' || k.key == 'X')) { copy_selection(); page_key(k); }
        else page_type(k);
        break;
    case MODE_HINT: hint_key(k); break;
    case MODE_URL: url_key(k); break;
    case MODE_LIST:
        if (k.key == K_HELP) { list_free(); mode = MODE_NAV; dirty = 1; break; }
        if (k.key == 27 && L.act == fp_act) fp_clear();
        list_key(k);
        break;
    case MODE_FIND: find_key(k); break;
    case MODE_DIALOG: dialog_key(k); break;
    case MODE_SELECT: sel_key(k); break;
    case MODE_QR: qr_key(k); break;
    case MODE_DRAG: drag_key(k); break;
    }
}

/* ------------------------------------------------------------------ CDP events */
static int is_main_frame(struct tab *t, const char *msg, const char *key)
{
    char fid[48];
    js_str(js_get(msg, key), fid, sizeof fid);
    return t && !strcmp(fid, t->tid);
}

static char last_auto_video[2048];

static void url_changed(struct tab *t)
{
    if (t == T() && auto_video && !video_active() && video_is_url(t->url) && video_available() && strcmp(last_auto_video, t->url)) {
        snprintf(last_auto_video, sizeof last_auto_video, "%s", t->url);
        play_video();
    }
}

static void on_event(const char *method, const char *msg, const char *sess)
{
    struct tab *t = *sess ? tab_by_sess(sess) : NULL;
    const char *p = js_get(msg, "params");
    if (!strcmp(method, "Page.screencastFrame")) {
        cdp_call(sess, NULL, 0, "Page.screencastFrameAck", "\"sessionId\":%d", (int)js_num(js_get(p, "sessionId"), 0));
        if (!t || t != T() || video_active()) return;
        const char *d = js_get(p, "data");
        if (!d || *d != '"') return;
        const char *e = strchr(d + 1, '"');
        if (!e) return;
        int ow, oh;
        if (img_decode_b64(d + 1, e - d - 1, pagebuf, fb_w, page_h(), &ow, &oh) == 0) {
            for (int y = 0; y < page_h(); y++)
                if (y >= oh) memset(pagebuf + (size_t)y * fb_w, 0, fb_w * 2);
                else if (ow < fb_w) memset(pagebuf + (size_t)y * fb_w + ow, 0, (fb_w - ow) * 2);
            page_have = 1;
            dirty = 1;
        }
        return;
    }
    if (!strcmp(method, "Target.targetInfoChanged") || !strcmp(method, "Target.targetCreated")) {
        const char *ti = js_get(p, "targetInfo");
        char tid[48], type[24];
        js_str(js_get(ti, "targetId"), tid, sizeof tid);
        js_str(js_get(ti, "type"), type, sizeof type);
        if (strcmp(type, "page")) return;
        struct tab *x = tab_by_tid(tid);
        if (!x && !strcmp(method, "Target.targetCreated")) {
            char opener[48] = "";
            js_str(js_get(ti, "openerId"), opener, sizeof opener);
            if (*opener || pending_creates <= 0) {
                if (!*opener && pending_creates <= 0) return;      /* the initial about:blank */
                int i = tab_new(NULL, 0);                          /* popup / target=_blank */
                if (i < 0) { cdp_call(NULL, NULL, 0, "Target.closeTarget", "\"targetId\":\"%s\"", tid); return; }
                struct tab *nt = &tabs[i];
                snprintf(nt->tid, sizeof nt->tid, "%s", tid);
                js_str(js_get(ti, "url"), nt->url, sizeof nt->url);
                nt->attaching = 1;
                cdp_call(NULL, on_attached, nt->uid, "Target.attachToTarget", "\"targetId\":\"%s\",\"flatten\":true", tid);
                tab_activate(i);
                ui_toast("New tab opened by page");
            }
            return;
        }
        if (!x) return;
        char url[2048], title[256];
        js_str(js_get(ti, "url"), url, sizeof url);
        js_str(js_get(ti, "title"), title, sizeof title);
        if (*url && !*x->pending) {
            int ch = strcmp(url, x->url);
            snprintf(x->url, sizeof x->url, "%s", url);
            if (ch) url_changed(x);
        }
        if (*title && strcmp(title, x->title)) {
            snprintf(x->title, sizeof x->title, "%s", title);
            if (!x->loading) hist_mem_add(x->url, x->title);
        }
        dirty = 1;
        return;
    }
    if (!strcmp(method, "Target.targetDestroyed") || !strcmp(method, "Target.targetCrashed")) {
        char tid[48];
        js_str(js_get(p, "targetId"), tid, sizeof tid);
        struct tab *x = tab_by_tid(tid);
        if (!x) return;
        if (!strcmp(method, "Target.targetCrashed")) {
            x->live = 0; x->tid[0] = 0; x->sess[0] = 0; x->crashed = 1; x->loading = 0;
            ui_toast("Page crashed (out of memory?) - R to reload");
            free_memory(1);
        } else {                                /* page closed itself */
            x->tid[0] = 0; x->live = 0;
            tab_close(x - tabs);
        }
        dirty = 1;
        return;
    }
    if (!strcmp(method, "Target.detachedFromTarget")) {
        char s2[48];
        js_str(js_get(p, "sessionId"), s2, sizeof s2);
        struct tab *x = tab_by_sess(s2);
        if (x) { x->live = 0; x->sess[0] = 0; }
        return;
    }
    if (!strcmp(method, "Browser.downloadWillBegin")) {
        char name[200];
        js_str(js_get(p, "suggestedFilename"), name, sizeof name);
        ui_toast("Downloading %s to ~/Downloads", name);
        return;
    }
    if (!strcmp(method, "Browser.downloadProgress")) {
        char st[24];
        js_str(js_get(p, "state"), st, sizeof st);
        if (!strcmp(st, "completed")) ui_toast("Download finished (~/Downloads)");
        else if (!strcmp(st, "canceled")) ui_toast("Download failed");
        return;
    }
    if (!t) return;
    if (!strcmp(method, "Page.frameStartedLoading")) {
        if (is_main_frame(t, p, "frameId")) { t->loading = 1; dirty = 1; }
    } else if (!strcmp(method, "Page.frameStoppedLoading")) {
        if (is_main_frame(t, p, "frameId")) { t->loading = 0; dirty = 1; }
    } else if (!strcmp(method, "Page.loadEventFired")) {
        t->loading = 0;
        history_add(t->url, t->title);
        session_save();
        dirty = 1;
    } else if (!strcmp(method, "Page.frameNavigated")) {
        const char *fr = js_get(p, "frame");
        if (!js_get(fr, "parentId")) {
            js_str(js_get(fr, "url"), t->url, sizeof t->url);
            if (t == T() && mode == MODE_INSERT) mode = MODE_NAV;
            if (fc.active && !strcmp(fc.sess, sess)) fc.active = 0;
            url_changed(t);
            dirty = 1;
        }
    } else if (!strcmp(method, "Page.navigatedWithinDocument")) {
        if (is_main_frame(t, p, "frameId")) {
            js_str(js_get(p, "url"), t->url, sizeof t->url);
            history_add(t->url, t->title);
            url_changed(t);
            dirty = 1;
        }
    } else if (!strcmp(method, "Page.javascriptDialogOpening")) {
        snprintf(dlg.sess, sizeof dlg.sess, "%s", sess);
        js_str(js_get(p, "type"), dlg.type, sizeof dlg.type);
        js_str(js_get(p, "message"), dlg.msg, sizeof dlg.msg);
        char def[1024] = "";
        js_str(js_get(p, "defaultPrompt"), def, sizeof def);
        line_set(&dlg.in, def);
        if (t != T()) tab_activate(t - tabs);
        if (mode == MODE_LIST) list_free();
        mode = MODE_DIALOG;
        dirty = 1;
    } else if (!strcmp(method, "Page.fileChooserOpened")) {
        const char *bn = js_get(p, "backendNodeId");
        char m[24] = "";
        if (!bn) { ui_toast("This page asks for a file in an unsupported way"); return; }
        js_str(js_get(p, "mode"), m, sizeof m);
        fc.active = 1; fc.node = (int)js_num(bn, 0); fc.multiple = !strcmp(m, "selectMultiple");
        snprintf(fc.sess, sizeof fc.sess, "%s", sess);
        if (t != T()) tab_activate(t - tabs);
        if (mode == MODE_DIALOG || mode == MODE_QR || video_active()) return;
        if (mode == MODE_DRAG) drag_end(0);
        fp_drop = 0;
        fp_load(*fp_dir ? fp_dir : dldir, NULL);
    } else if (!strcmp(method, "Input.dragIntercepted")) {
        if (t == T()) drag_intercepted(p);
    } else if (!strcmp(method, "Page.javascriptDialogClosed")) {
        if (mode == MODE_DIALOG) { mode = MODE_NAV; dirty = 1; }
    }
}

/* ------------------------------------------------------------------ drawing */
static const char *const arrow[] = {
    "X.........", "XX........", "XWX.......", "XWWX......", "XWWWX.....", "XWWWWX....", "XWWWWWX...",
    "XWWWWWWX..", "XWWWWWWWX.", "XWWWWXXXXX", "XWXWWX....", "XX.XWWX...", "X...XWWX..", "....XWWX..", ".....XX...",
};
static const char *const ibeam[] = {
    "XXX.XXX", ".XWXWX.", "..XWX..", "..XWX..", "..XWX..", "..XWX..", "..XWX..", "..XWX..", "..XWX..",
    "..XWX..", ".XWXWX.", "XXX.XXX",
};

static void draw_cursor(void)
{
    int beam = mode == MODE_INSERT || mode == MODE_SELECT;
    const char *const *bm = beam ? ibeam : arrow;
    int n = beam ? 12 : 15, ox = beam ? -3 : 0, oy = beam ? -6 : 0;
    uint16_t fill = clk.active ? C_YEL : mode == MODE_DRAG ? (drag.data ? C_ACC : C_GRN) : C_FG;
    for (int y = 0; y < n; y++)
        for (int x = 0; bm[y][x]; x++)
            if (bm[y][x] != '.') {
                int py = cy + y + oy;
                if (py >= page_y()) fb_pixel(cx + x + ox, py, bm[y][x] == 'X' ? 0x0000 : fill);
            }
}

static void draw_bar(void)
{
    if (fullscreen && !(toast_until > now_ms())) return;
    int y = fullscreen ? fb_h - 12 : 0;
    struct tab *t = T();
    fb_fill(0, y, fb_w, 12, C_BAR);
    char left[16], right[48] = "";
    snprintf(left, sizeof left, "%d/%d", cur + 1, ntabs);
    int x = fb_textn(F_SM, 2, y, 60, left, C_ACC, C_BAR) + 4;
    /* right side: mode, load state, memory */
    const char *badge = mode == MODE_INSERT ? "TYPE" : mode == MODE_HINT ? "HINT" : mode == MODE_SELECT ? (sel_mark ? "MARK" : "SEL") : mode == MODE_DRAG ? "DRAG" : NULL;
    static const char spin[] = "|/-\\";
    int sticky = input_sticky();
    snprintf(right, sizeof right, "%s%s%s%s%s%dM", http_running() ? "WEB " : "",
             sticky & 0x11 ? "SH " : "", sticky & 0x22 ? "CT " : "", sticky & 0x44 ? "AL " : "",
             t && (t->loading || t->attaching) ? (char[]){spin[(now_ms() / 200) % 4], ' ', 0} : "", memmb);
    int rw = text_width(F_SM, right);
    int bw = badge ? text_width(F_SM, badge) + 6 : 0;
    int vs = input_vnimed() ? ext_ime : ime_on ? (ime.method == VN_VNI ? 2 : 1) : 0;
    const char *vn = vs ? (vs == 2 ? "VNI" : "VN") : NULL;
    int vw = vn ? text_width(F_SM, vn) + 6 : 0;
    fb_textn(F_SM, fb_w - rw - 2, y, fb_w, right, memmb >= 0 && memmb < 60 ? C_RED : C_DIM, C_BAR);
    if (badge) {
        fb_fill(fb_w - rw - bw - 4, y + 1, bw - 2, 10, mode == MODE_INSERT || mode == MODE_DRAG ? C_GRN : mode == MODE_SELECT ? C_ACC : C_YEL);
        fb_textn(F_SM, fb_w - rw - bw - 2, y, fb_w, badge, 0x0000, TRANSPARENT);
    }
    if (vn) {
        fb_fill(fb_w - rw - bw - vw - 4, y + 1, vw - 2, 10, C_RED);
        fb_textn(F_SM, fb_w - rw - bw - vw - 2, y, fb_w, vn, 0xFFFF, TRANSPARENT);
        bw += vw;
    }
    int xmax = fb_w - rw - bw - 6;
    if (toast_until > now_ms()) fb_textn(F_SM, x, y, xmax, toast_msg, C_YEL, C_BAR);
    else if (t) {
        char host[80];
        host_of(t->url, host, sizeof host);
        const char *ti = *t->title ? t->title : host;
        if (t->crashed) ti = "Crashed - press R to reload";
        fb_textn(F_SM, x, y, xmax, ti, C_FG, C_BAR);
    }
    if (t && t->loading) fb_fill(0, y + 11, (int)((now_ms() / 30) % fb_w), 1, C_ACC);
}

/* what the common keys do right now, for people who have not learned them yet */
static void draw_keybar(void)
{
    if (!kb_h()) return;
    int y = fb_h - kb_h();
    struct tab *t = T();
    const char *spec;
    if (mode == MODE_INSERT) spec = "Enter:@rsend Esc:done_typing Fn+arrows:move_in_text";
    else if (mode == MODE_HINT) spec = "a-z:type_the_letters_on_a_yellow_tag Bksp:undo Esc:cancel";
    else if (mode == MODE_DIALOG) spec = "Enter:OK Esc:cancel";
    else if (mode == MODE_DRAG) spec = "FXZC:@m Enter:drop J/K:@s Esc:cancel";
    else if (mode == MODE_SELECT) spec = sel_mark ? "FXZC:extend Enter:copy V:unmark J/K:@s Esc:cancel"
                                                  : "FXZC:@m V:mark W:word P:para A:all Enter:copy Esc";
    else if (t && video_is_url(t->url) && video_available())
        spec = "FXZC:@m Enter:@cclick Y:@pplay_video O:@f Bksp:@b M:@=menu";
    else spec = "FXZC:@m Enter:@cclick J/K:@s Tab:links O:@f Bksp:@b M:@=menu";
    fb_fill(0, y, fb_w, kb_h(), 0x18C3);
    fb_keybar(2, y, fb_w, spec, 0x18C3);
}

static void render(void)
{
    if (video_active()) return;
    int py = page_y(), ph = page_h();
    if (mode == MODE_URL) draw_url();
    else if (mode == MODE_LIST) draw_list();
    else if (mode == MODE_QR) draw_qr();
    else {
        if (page_have) fb_blit(0, py, fb_w, ph, pagebuf, fb_w);
        else {
            fb_fill(0, py, fb_w, ph, 0x10A2);
            struct tab *t = T();
            fb_textn(F_MD, 10, py + ph / 2 - 20, fb_w, t && t->crashed ? "Page crashed - R to reload" : "Loading...", C_FG, 0x10A2);
            if (t) { char host[80]; host_of(t->url, host, sizeof host); fb_textn(F_SM, 10, py + ph / 2, fb_w - 10, host, C_DIM, 0x10A2); }
            if (!kb_h()) fb_textn(F_TINY, 10, fb_h - 12, fb_w, "M menu  ? keys  O open URL", C_DIM, 0x10A2);
        }
        if (mode == MODE_HINT) draw_hints();
        if (mode == MODE_FIND) {
            fb_fill(0, fb_h - 13, fb_w, 13, C_BAR);
            fb_textn(F_SM, 2, fb_h - 12, 40, "Find", C_ACC, C_BAR);
            draw_line(&find_line, 32, fb_h - 12, fb_w - 34, C_FG, C_BG);
        }
        if (mode != MODE_HINT) draw_cursor();
        if (mode != MODE_FIND) draw_keybar();
        draw_bar();
        if (mode == MODE_DIALOG) draw_dialog();
    }
    if ((input_vnimed() ? ext_ime : ime_on) && mode == MODE_URL) {      /* the URL screen has no status bar */
        const char *lb = (input_vnimed() ? ext_ime == 2 : ime.method == VN_VNI) ? "VNI" : "VN";
        int w = text_width(F_SM, lb) + 6;
        fb_fill(fb_w - w, 0, w, 12, 0xC9E7);
        fb_textn(F_SM, fb_w - w + 3, 0, fb_w, lb, 0, TRANSPARENT);
    }
    fb_flush(0, fb_h);
    last_render = now_ms();
    dirty = 0;
}

/* ------------------------------------------------------------------ main */
static volatile sig_atomic_t got_sig;
static void on_sig(int s) { if (s == SIGCHLD) return; got_sig = s; }

static void on_discover(const char *msg, long ctx) { (void)msg; (void)ctx; }
static int engine_fails;
static char profile[600];

static int engine_start(void)
{
    if (cdp_start(profile, fb_w, page_h()) < 0) return -1;
    cdp_call(NULL, on_discover, 0, "Target.setDiscoverTargets", "\"discover\":true");
    char b[1300];
    js_esc(b, 0, sizeof b, dldir);
    cdp_call(NULL, NULL, 0, "Browser.setDownloadBehavior", "\"behavior\":\"allow\",\"downloadPath\":%s,\"eventsEnabled\":true", b);
    return 0;
}

/* the engine is gone (killed or crashed): keep the tabs as URLs and start a fresh one */
static void tabs_detach_all(int crashed)
{
    for (int i = 0; i < ntabs; i++) {
        if (tabs[i].live || tabs[i].attaching) tabs[i].crashed = crashed;
        if (*tabs[i].pending) { snprintf(tabs[i].url, sizeof tabs[i].url, "%s", tabs[i].pending); tabs[i].pending[0] = 0; }
        tabs[i].live = tabs[i].attaching = tabs[i].loading = 0;
        tabs[i].tid[0] = tabs[i].sess[0] = 0;
    }
    pending_creates = 0;
    clk.active = 0; focus_check_at = 0; fc.active = 0;
    free(drag.data); drag.data = NULL;
    if (mode == MODE_HINT || mode == MODE_INSERT || mode == MODE_DIALOG || mode == MODE_SELECT || mode == MODE_DRAG) mode = MODE_NAV;
    page_have = 0;
}

static void engine_restart(const char *why)
{
    tabs_detach_all(1);
    engine_start();
    ui_toast("%s", why);
}

int main(int argc, char **argv)
{
    const char *home = getenv("HOME");
    if (!home) home = "/tmp";
    const char *xc = getenv("XDG_CONFIG_HOME"), *xd = getenv("XDG_DATA_HOME");
    if (xc) snprintf(cfgdir, sizeof cfgdir, "%s/zerobrowser", xc); else snprintf(cfgdir, sizeof cfgdir, "%s/.config/zerobrowser", home);
    if (xd) snprintf(datadir, sizeof datadir, "%s/zerobrowser", xd); else snprintf(datadir, sizeof datadir, "%s/.local/share/zerobrowser", home);
    mkdirs(cfgdir); mkdirs(datadir);
    char dl[600];
    snprintf(dl, sizeof dl, "%s/Downloads", home);
    mkdirs(dl);

    const char *start_url = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) { printf("zerobrowser %s\n", ZB_VERSION); return 0; }
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            printf("usage: zerobrowser [URL]\nKeys: press ? inside the browser.\n");
            return 0;
        }
        start_url = argv[i];
    }

    F_TINY = &zt_fonts[0]; F_SM = &zt_fonts[1]; F_MD = &zt_fonts[2];
    const char *fbdev = getenv("ZB_FB");
    if (!fbdev) fbdev = getenv("APPLAUNCH_LINUX_FBDEV_DEVICE");
    if (!fbdev) fbdev = getenv("LV_LINUX_FBDEV_DEVICE");
    if (!fbdev) fbdev = "/dev/fb0";
    if (fb_open(fbdev) < 0) return 1;
    pagebuf = calloc((size_t)fb_w * fb_h, 2);
    if (!img_have_jpeg()) { fprintf(stderr, "zerobrowser: libturbojpeg.so.0 not found\n"); return 1; }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sig;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    settings_load();
    ext_ime_load();
    bm_load();
    history_load();
    input_init(getenv("ZB_INPUT"));

    fb_fill(0, 0, fb_w, fb_h, 0x10A2);
    fb_textn(F_MD, 10, 60, fb_w, "zerobrowser", C_ACC, 0x10A2);
    fb_textn(F_SM, 10, 80, fb_w, "starting engine...", C_DIM, 0x10A2);
    fb_flush(0, fb_h);

    snprintf(profile, sizeof profile, "%s/profile", cfgdir);
    snprintf(dldir, sizeof dldir, "%s", dl);
    if (engine_start() < 0) { fprintf(stderr, "zerobrowser: cannot start chromium\n"); return 1; }

    /* restore the previous session (only the active tab gets a renderer) */
    {
        char p[600], line[2400];
        path_join(p, sizeof p, cfgdir, "session");
        FILE *f = start_url ? NULL : fopen(p, "r");
        int want = 0;
        if (f) {
            if (fgets(line, sizeof line, f)) want = atoi(line);
            while (ntabs < MAXTABS && fgets(line, sizeof line, f)) {
                line[strcspn(line, "\n")] = 0;
                char *tb = strchr(line, '\t');
                if (tb) *tb++ = 0;
                if (!*line) continue;
                int i = tab_new(line, 0);
                if (i >= 0 && tb) snprintf(tabs[i].title, sizeof tabs[i].title, "%s", tb);
            }
            fclose(f);
        }
        if (start_url) { char u[4096]; resolve_input(start_url, u, sizeof u); tab_new(u, 1); }
        else if (ntabs) tab_activate(want >= 0 && want < ntabs ? want : 0);
        else {
            tab_new(*home_url ? home_url : "about:blank", 1);
            if (!*home_url) url_open(0);
        }
    }

    long esc_down = 0;
    (void)esc_down;
    memmb = mem_avail_mb();
    next_status = now_ms() + 2000;
    long next_reap = now_ms() + 60000;

    /* with ZB_CDP_PORT, publish the active tab's targetId so external CDP
     * clients drive the tab on screen, not a frozen background one */
    const char *cdp_port = getenv("ZB_CDP_PORT");
    char active_tid[48] = "";

    while (!quit && !got_sig) {
        if (cdp_port && strcmp(T() ? T()->tid : "", active_tid)) {
            snprintf(active_tid, sizeof active_tid, "%s", T() ? T()->tid : "");
            FILE *af = fopen("/tmp/zerobrowser-cdp", "w");
            if (af) { fprintf(af, "%s %s\n", cdp_port, active_tid); fclose(af); }
        }
        struct pollfd pf[32];
        int ifd[8], nin = input_fds(ifd, 8), n = 0;
        for (int i = 0; i < nin; i++) { pf[n].fd = ifd[i]; pf[n].events = POLLIN; n++; }
        int cdpi = n;
        pf[n].fd = cdp_fd(); pf[n].events = POLLIN; n++;
        int vfd[4]; short vev[4];
        int nv = video_fds(vfd, vev, 4), vbase = n;
        for (int i = 0; i < nv; i++) { pf[n].fd = vfd[i]; pf[n].events = vev[i]; n++; }
        if (http_running() && mode != MODE_QR && now_ms() - http_last_ms > HTTP_IDLE_MS) { http_stop(); dirty = 1; }
        int hfd[12]; short hev[12];
        int nh = http_fds(hfd, hev, 12), hbase = n;
        for (int i = 0; i < nh; i++) { pf[n].fd = hfd[i]; pf[n].events = hev[i]; n++; }

        long now = now_ms();
        long to = 1000;
        int rd = input_repeat_due();
        if (rd >= 0 && rd < to) to = rd;
        if (dirty) to = 0 > 33 - (now - last_render) ? 0 : 33 - (now - last_render);
        if (clk.active && clk.deadline - now < to) to = clk.deadline - now;
        if (focus_check_at && focus_check_at - now < to) to = focus_check_at - now;
        if (move_pending && 40 - (now - last_move_sent) < to) to = 40 - (now - last_move_sent);
        if (toast_until > now && toast_until - now < to) to = toast_until - now;
        if (T() && (T()->loading || T()->attaching) && to > 200) to = 200;
        if (video_active()) { int vt = video_timeout(); if (vt >= 0 && vt < to) to = vt; }
        if (to < 0) to = 0;

        int r = poll(pf, n, (int)to);
        if (r < 0 && errno != EINTR) break;
        now = now_ms();
        int was_video = video_active();
        if (r > 0) {
            for (int i = 0; i < nin; i++)
                if (pf[i].revents) {
                    struct keyev ev[32];
                    int k = input_read(pf[i].fd, ev, 32);
                    for (int j = 0; j < k; j++) handle_key(ev[j]);
                }
            if (pf[cdpi].revents) {
                if (cdp_pump(on_event) < 0) {
                    if (++engine_fails > 3) {
                        fb_fill(0, 0, fb_w, fb_h, 0x0000);
                        fb_textn(F_MD, 10, 70, fb_w, "Browser engine keeps stopping.", C_RED, 0);
                        fb_flush(0, fb_h);
                        sleep(2);
                        break;
                    }
                    cdp_stop();
                    engine_restart("Engine restarted - R to reload");
                    continue;
                }
            }
            for (int i = 0; i < nv; i++) if (pf[vbase + i].revents) video_handle(pf[vbase + i].fd);
            for (int i = 0; i < nh; i++) if (pf[hbase + i].revents) http_handle(pf[hbase + i].fd, pf[hbase + i].revents);
        }
        struct keyev rk;
        if (input_repeat(&rk)) handle_key(rk);
        if (video_active()) video_tick();
        if (was_video && !video_active()) {           /* back from the player: bring the engine back */
            if (T()) tab_wake(T());
            dirty = 1;
        }
        if (!was_video && video_active()) {           /* the player needs the RAM: park the engine */
            cdp_stop();
            tabs_detach_all(0);
        }

        if (clk.active && now >= clk.deadline) {      /* page busy: click anyway */
            clk.active = 0;
            if (!clk.newtab) click_now(clk.x, clk.y);
        }
        if (focus_check_at && now >= focus_check_at) {
            focus_check_at = 0;
            if (S() && mode == MODE_NAV) eval(S(), on_focus, clk.insert, JS_FOCUS);
        }
        if (move_pending && now - last_move_sent >= 40) {
            move_pending = 0; last_move_sent = now;
            if (mode == MODE_DRAG) drag_move();
            else { mouse_ev("mouseMoved", cx, cy, 0); sel_extend(); }
        }
        if (now >= next_status) {
            next_status = now + 1000;
            int m = mem_avail_mb();
            if (m != memmb) { memmb = m; dirty = 1; }
            if (video_active()) m = -1;         /* engine is parked while the player runs */
            if (m >= 0 && m < 45) { free_memory(1); enforce_live_limit(); }
            static int low_count;
            low_count = m >= 0 && m < 30 ? low_count + 1 : 0;
            if (low_count >= 2) {               /* emergency brake: kill the engine before the system thrashes */
                low_count = 0;
                cdp_kill();                     /* stays down until a page is needed again */
                tabs_detach_all(1);
                ui_toast("Low memory: page unloaded - R to reload");
            }
        }
        if (now >= next_reap) { next_reap = now + 60000; free_memory(0); }
        if (toast_until && now >= toast_until) { toast_until = 0; dirty = 1; }
        if (T() && (T()->loading || T()->attaching) && now - last_render > 200) dirty = 1;
        if (dirty && now - last_render >= 33) render();
    }

    session_save();
    http_stop();
    video_close();
    cdp_stop();
    fb_fill(0, 0, fb_w, fb_h, 0);
    fb_flush(0, fb_h);
    return 0;
}
