/* Tiny single-threaded HTTP server for the web clipboard page.
 * It only exists while the user has switched it on, runs inside the main poll
 * loop, and every request must carry the random token shown in the QR code.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include "zb.h"

#include "page.h"   /* generated from src/page.html by the Makefile */

#define NCONN 8
#define HDR_MAX 8192
#define PREVIEW 32768       /* bytes of each entry sent in the list */
#define CONN_TIMEOUT 15000      /* without any progress */
#define UPLOAD_MAX (1024LL * 1024 * 1024)

struct conn {
    int fd; char *in; int inlen, incap; char *out; int outlen, outpos; long t0;
    int up, upfd; long long uprem; char uppath[1024];    /* file upload streamed to disk */
    int dl, dlfd; long long dlrem;                       /* file download sent after the header */
};
static struct conn cs[NCONN];
static int lfd = -1;
int http_port = 8090;
char http_token[12];
long http_last_ms;

struct sbuf { char *p; int n, cap; };

static void sb_add(struct sbuf *s, const char *d, int len)
{
    if (s->n + len + 1 > s->cap) {
        int cap = (s->n + len + 1) * 2;
        char *np = realloc(s->p, cap);
        if (!np) return;
        s->p = np; s->cap = cap;
    }
    memcpy(s->p + s->n, d, len);
    s->n += len;
    s->p[s->n] = 0;
}
static void sb_str(struct sbuf *s, const char *d) { sb_add(s, d, strlen(d)); }

static void sb_json(struct sbuf *s, const char *d, int len)
{
    char e[8];
    sb_add(s, "\"", 1);
    for (int i = 0; i < len; i++) {
        unsigned char c = d[i];
        if (c == '"' || c == '\\') { e[0] = '\\'; e[1] = c; sb_add(s, e, 2); }
        else if (c == '\n') sb_add(s, "\\n", 2);
        else if (c == '\t') sb_add(s, "\\t", 2);
        else if (c < 0x20 || c == 0x7F) sb_add(s, e, snprintf(e, sizeof e, "\\u%04x", c));
        else sb_add(s, (char *)&c, 1);
    }
    sb_add(s, "\"", 1);
}

static void closeconn(struct conn *c)
{
    if (c->fd >= 0) close(c->fd);
    if (c->up) { close(c->upfd); unlink(c->uppath); }   /* unfinished upload */
    if (c->dl) close(c->dlfd);
    free(c->in); free(c->out);
    memset(c, 0, sizeof *c);
    c->fd = -1;
}

int http_running(void) { return lfd >= 0; }

int http_url(char *buf, int n)
{
    struct ifaddrs *ifa, *i;
    char ip[INET_ADDRSTRLEN] = "";
    if (getifaddrs(&ifa) < 0) return 0;
    for (i = ifa; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        if (!(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
        if (ip[0] && strncmp(i->ifa_name, "wl", 2)) continue;   /* prefer Wi-Fi */
        inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, ip, sizeof ip);
    }
    freeifaddrs(ifa);
    if (!ip[0]) return 0;
    snprintf(buf, n, "http://%s:%d/?t=%s", ip, http_port, http_token);
    return 1;
}

int http_start(int port)
{
    int one = 1;
    if (lfd >= 0) return 0;
    if (!http_token[0]) {
        unsigned char r[8] = {0};
        int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (fd < 0 || read(fd, r, sizeof r) != sizeof r) { if (fd >= 0) close(fd); return -1; }
        close(fd);
        for (int i = 0; i < 8; i++) http_token[i] = "abcdefghijkmnpqrstuvwxyz23456789"[r[i] & 31];
    }
    for (int i = 0; i < NCONN; i++) cs[i].fd = -1;
    for (int tries = 0; tries < 10; tries++, port++) {
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_ANY) };
        int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) return -1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(fd, (struct sockaddr *)&a, sizeof a) == 0 && listen(fd, 8) == 0) {
            lfd = fd; http_port = port; http_last_ms = now_ms();
            return 0;
        }
        close(fd);
    }
    return -1;
}

void http_stop(void)
{
    if (lfd < 0) return;
    close(lfd);
    lfd = -1;
    for (int i = 0; i < NCONN; i++) if (cs[i].fd >= 0) closeconn(&cs[i]);
}

int http_fds(int *fds, short *events, int max)
{
    int n = 0;
    long now = now_ms();
    if (lfd < 0) return 0;
    fds[n] = lfd; events[n++] = POLLIN;
    for (int i = 0; i < NCONN; i++) {
        if (cs[i].fd < 0) continue;
        if (now - cs[i].t0 > CONN_TIMEOUT) { closeconn(&cs[i]); continue; }
        if (n < max) { fds[n] = cs[i].fd; events[n++] = cs[i].out ? POLLOUT : POLLIN; }
    }
    return n;
}

static void respond(struct conn *c, int code, const char *ctype, const char *body, int len)
{
    char h[256];
    const char *msg = code == 200 ? "OK" : code == 403 ? "Forbidden" : code == 404 ? "Not Found"
                    : code == 413 ? "Payload Too Large" : code == 500 ? "Internal Server Error" : "Bad Request";
    int hl = snprintf(h, sizeof h,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
        "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n",
        code, msg, ctype, len);
    c->out = malloc(hl + len + 1);
    if (!c->out) { closeconn(c); return; }
    memcpy(c->out, h, hl);
    memcpy(c->out + hl, body, len);
    c->outlen = hl + len;
    c->outpos = 0;
}
static void text(struct conn *c, int code, const char *s) { respond(c, code, "text/plain; charset=utf-8", s, strlen(s)); }

static int qparam(const char *q, const char *key, char *out, int n)
{
    int kl = strlen(key);
    out[0] = 0;
    while (q && *q) {
        if (!strncmp(q, key, kl) && q[kl] == '=') {
            int i = 0;
            for (q += kl + 1; *q && *q != '&' && i < n - 1; q++) out[i++] = *q;
            out[i] = 0;
            return 1;
        }
        q = strchr(q, '&');
        if (q) q++;
    }
    return 0;
}

static void list(struct conn *c)
{
    struct sbuf s = {0};
    int ids[CLIP_KEEP + 8], n = clip_list(ids, CLIP_KEEP + 8);
    char num[64];
    sb_str(&s, "{\"lang\":\"en\",\"chooser\":"); sb_str(&s, http_chooser() ? "true" : "false"); sb_str(&s, ",\"items\":[");
    for (int i = 0, first = 1; i < n; i++) {
        int len, show;
        char *d = clip_get(ids[i], &len);
        if (!d) continue;
        show = len > PREVIEW ? PREVIEW : len;
        while (show < len && show > 0 && (d[show] & 0xC0) == 0x80) show--;   /* whole UTF-8 chars */
        sb_add(&s, num, snprintf(num, sizeof num, "%s{\"id\":%d,\"len\":%d,\"trunc\":%s,\"text\":",
                                 first ? "" : ",", ids[i], len, show < len ? "true" : "false"));
        sb_json(&s, d, show);
        sb_add(&s, "}", 1);
        free(d);
        first = 0;
    }
    sb_str(&s, "]}");
    if (s.p) respond(c, 200, "application/json; charset=utf-8", s.p, s.n);
    else text(c, 400, "out of memory");
    free(s.p);
}

static void dl_list(struct conn *c);
static void dl_get(struct conn *c, const char *q);

static void route(struct conn *c, const char *method, char *path, const char *body, int blen)
{
    char tok[16], ids[16];
    char *q = strchr(path, '?');
    if (q) *q++ = 0;
    qparam(q, "t", tok, sizeof tok);
    if (strcmp(tok, http_token)) { text(c, 403, "Invalid token. Scan the QR code on the device again.\n"); return; }
    http_last_ms = now_ms();
    int id = qparam(q, "id", ids, sizeof ids) ? atoi(ids) : 0;
    int post = !strcmp(method, "POST"), get = !strcmp(method, "GET");

    if (get && !strcmp(path, "/"))
        respond(c, 200, "text/html; charset=utf-8", zb_page, (int)sizeof zb_page - 1);
    else if (get && !strcmp(path, "/api/list"))
        list(c);
    else if (get && !strcmp(path, "/api/get") && id > 0) {
        int len;
        char *d = clip_get(id, &len);
        if (d) respond(c, 200, "text/plain; charset=utf-8", d, len); else text(c, 404, "not found\n");
        free(d);
    }
    else if (post && !strcmp(path, "/api/add")) {
        if (blen > 0) clip_add(body, blen);
        text(c, blen > 0 ? 200 : 400, blen > 0 ? "ok\n" : "empty\n");
    }
    else if (post && !strcmp(path, "/api/use") && id > 0) { clip_use(id); text(c, 200, "ok\n"); }
    else if (post && !strcmp(path, "/api/del") && id > 0) { clip_del(id); text(c, 200, "ok\n"); }
    else if (post && !strcmp(path, "/api/type")) {
        if (id > 0) {
            int len;
            char *d = clip_get(id, &len);
            if (d) http_type(d, len);
            free(d);
        } else if (blen > 0) http_type(body, blen);
        text(c, 200, "ok\n");
    }
    else if (get && !strcmp(path, "/api/dl/list")) dl_list(c);
    else if (get && !strcmp(path, "/api/dl/get")) dl_get(c, q);
    else if (post && !strcmp(path, "/api/files")) {     /* names returned by /api/upload, one per line */
        char act[16], *copy = strndup(body, blen), *paths[32], *sv = NULL;
        int n = 0;
        qparam(q, "act", act, sizeof act);
        for (char *s = copy ? strtok_r(copy, "\n", &sv) : NULL; s && n < 32; s = strtok_r(NULL, "\n", &sv)) {
            if (!*s || strchr(s, '/') || !strcmp(s, ".") || !strcmp(s, "..")) continue;
            if (asprintf(&paths[n], "%s/%s", zb_dldir(), s) < 0) continue;
            if (access(paths[n], R_OK)) { free(paths[n]); continue; }
            n++;
        }
        int r = n ? http_files(!strcmp(act, "drop"), (const char *const *)paths, n) : -1;
        text(c, n ? 200 : 400, r == 1 ? "attached\n" : r == 2 ? "dropped\n" : n ? "saved\n" : "no files\n");
        for (int i = 0; i < n; i++) free(paths[i]);
        free(copy);
    }
    else text(c, 404, "not found\n");
}

/* ---- file upload: POST /api/upload?name=...  raw body, written straight to ~/Downloads */
static void clean_name(const char *raw, char *out, int n)
{
    char d[1024];
    int k = 0, j = 0;
    for (const char *p = raw; *p && k < (int)sizeof d - 1; p++) {
        if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            char h[3] = { p[1], p[2], 0 };
            d[k++] = (char)strtol(h, NULL, 16);
            p += 2;
        } else d[k++] = *p;
    }
    d[k] = 0;
    const char *b = d, *s;
    if ((s = strrchr(b, '/'))) b = s + 1;
    if ((s = strrchr(b, '\\'))) b = s + 1;
    while (*b == '.' || *b == ' ') b++;
    for (; *b && j < n - 1; b++) out[j++] = (unsigned char)*b < 0x20 || *b == 0x7F ? '_' : *b;
    if (*b) while (j > 0 && (out[j - 1] & 0xC0) == 0x80) j--;        /* cut: drop a partial UTF-8 char */
    if (*b && j > 0 && (out[j - 1] & 0x80)) j--;
    out[j] = 0;
    if (!j) snprintf(out, n, "upload");
}

static int up_open(struct conn *c, const char *name)
{
    const char *dot = strrchr(name, '.');
    int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
    for (int i = 0; i < 100; i++) {
        if (i) snprintf(c->uppath, sizeof c->uppath, "%s/%.*s (%d)%s", zb_dldir(), stem, name, i, name + stem);
        else snprintf(c->uppath, sizeof c->uppath, "%s/%s", zb_dldir(), name);
        int fd = open(c->uppath, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0 || errno != EEXIST) return fd;
    }
    return -1;
}

static void up_fail(struct conn *c, const char *why)
{
    close(c->upfd); unlink(c->uppath);
    c->up = 0;
    text(c, 500, why);
    ui_toast("Upload failed");
}

static void up_done(struct conn *c)
{
    struct sbuf s = {0};
    const char *base = strrchr(c->uppath, '/') + 1;
    close(c->upfd);
    c->up = 0;
    sb_str(&s, "{\"name\":");
    sb_json(&s, base, strlen(base));
    sb_str(&s, "}");
    if (s.p) respond(c, 200, "application/json; charset=utf-8", s.p, s.n); else text(c, 500, "out of memory\n");
    free(s.p);
    ui_toast("Received %s (~/Downloads)", base);
}

static int up_write(struct conn *c, const char *d, long long n)
{
    while (n > 0) {
        ssize_t w = write(c->upfd, d, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { up_fail(c, errno == ENOSPC ? "disk full\n" : "cannot write the file\n"); return -1; }
        d += w; n -= w; c->uprem -= w;
    }
    return 0;
}

static void up_start(struct conn *c, char *path, const char *body, int have, long long clen)
{
    char tok[16], raw[1024], name[256];
    char *q = strchr(path, '?');
    if (q) *q++ = 0;
    qparam(q, "t", tok, sizeof tok);
    if (strcmp(tok, http_token)) { text(c, 403, "Invalid token. Scan the QR code on the device again.\n"); return; }
    http_last_ms = now_ms();
    if (clen <= 0) { text(c, 400, "empty\n"); return; }
    if (clen > UPLOAD_MAX) { text(c, 413, "too large\n"); return; }
    qparam(q, "name", raw, sizeof raw);
    clean_name(raw, name, sizeof name);
    if ((c->upfd = up_open(c, name)) < 0) { text(c, 500, "cannot create the file\n"); return; }
    c->up = 1;
    c->uprem = clen;
    if (have > clen) have = clen;
    if (have > 0 && up_write(c, body, have) < 0) return;
    free(c->in); c->in = NULL; c->inlen = c->incap = 0;      /* the rest goes straight to disk */
    if (!c->uprem) up_done(c);
}

/* ---- ~/Downloads for the phone: list, and stream one file with sendfile() */
struct dent { char *name; long long size; long mtime; };

static int dent_cmp(const void *a, const void *b)
{
    const struct dent *x = a, *y = b;
    return x->mtime < y->mtime ? 1 : x->mtime > y->mtime ? -1 : strcmp(x->name, y->name);
}

static void dl_list(struct conn *c)
{
    DIR *d = opendir(zb_dldir());
    struct dent *v = NULL;
    int n = 0, cap = 0;
    struct dirent *e;
    while (d && (e = readdir(d)) && n < 2000) {
        struct stat st;
        char p[1300];
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", zb_dldir(), e->d_name);
        if (stat(p, &st) < 0 || !S_ISREG(st.st_mode)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            struct dent *nv = realloc(v, cap * sizeof *v);
            if (!nv) break;
            v = nv;
        }
        v[n].name = strdup(e->d_name);
        if (!v[n].name) break;
        v[n].size = st.st_size; v[n].mtime = st.st_mtime;
        n++;
    }
    if (d) closedir(d);
    qsort(v, n, sizeof *v, dent_cmp);
    struct sbuf s = {0};
    char num[80];
    sb_str(&s, "{\"files\":[");
    for (int i = 0; i < n && i < 300; i++) {
        sb_str(&s, i ? ",{\"name\":" : "{\"name\":");
        sb_json(&s, v[i].name, strlen(v[i].name));
        sb_add(&s, num, snprintf(num, sizeof num, ",\"size\":%lld,\"mtime\":%ld}", v[i].size, v[i].mtime));
    }
    sb_str(&s, "]}");
    for (int i = 0; i < n; i++) free(v[i].name);
    free(v);
    if (s.p) respond(c, 200, "application/json; charset=utf-8", s.p, s.n); else text(c, 500, "out of memory\n");
    free(s.p);
}

static void dl_get(struct conn *c, const char *q)
{
    char raw[1024], name[512], path[1300], ascii[300], enc[1600], h[2600];
    struct stat st;
    qparam(q, "name", raw, sizeof raw);
    clean_name(raw, name, sizeof name);              /* decodes; never leaves ~/Downloads */
    snprintf(path, sizeof path, "%s/%s", zb_dldir(), name);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) { if (fd >= 0) close(fd); text(c, 404, "not found\n"); return; }
    int a = 0, k = 0;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        if (a < (int)sizeof ascii - 1) ascii[a++] = *p < 0x20 || *p >= 0x7F || *p == '"' || *p == '\\' ? '_' : *p;
        if (k < (int)sizeof enc - 4) {
            if (isalnum(*p) || *p == '.' || *p == '-' || *p == '_') enc[k++] = *p;
            else k += snprintf(enc + k, 4, "%%%02X", *p);
        }
    }
    ascii[a] = enc[k] = 0;
    int hl = snprintf(h, sizeof h,
        "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %lld\r\n"
        "Content-Disposition: attachment; filename=\"%s\"; filename*=UTF-8''%s\r\n"
        "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n",
        (long long)st.st_size, ascii, enc);
    c->out = malloc(hl);
    if (!c->out) { close(fd); closeconn(c); return; }
    memcpy(c->out, h, hl);
    c->outlen = hl; c->outpos = 0;
    c->dl = 1; c->dlfd = fd; c->dlrem = st.st_size;
}

static void up_recv(struct conn *c)
{
    char buf[16384];
    while (c->up) {
        ssize_t r = recv(c->fd, buf, c->uprem < (long long)sizeof buf ? c->uprem : (long long)sizeof buf, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == EAGAIN) return;
        if (r <= 0) { closeconn(c); return; }
        c->t0 = http_last_ms = now_ms();
        if (up_write(c, buf, r) < 0) return;
        if (!c->uprem) up_done(c);
    }
}

static void process(struct conn *c)
{
    char *end = memmem(c->in, c->inlen, "\r\n\r\n", 4);
    if (!end) {
        if (c->inlen >= HDR_MAX) text(c, 400, "bad request\n");
        return;
    }
    int hlen = end - c->in + 4;
    long long clen = 0;
    char method[8], path[2048];
    *end = 0;
    char *cl = strcasestr(c->in, "\nContent-Length:");
    if (cl) clen = atoll(cl + 16);
    int ok = sscanf(c->in, "%7s %2047s", method, path) == 2 && path[0] == '/';
    *end = '\r';
    if (!ok) { text(c, 400, "bad request\n"); return; }
    if (!strcmp(method, "POST") && !strncmp(path, "/api/upload?", 12)) {
        up_start(c, path, c->in + hlen, c->inlen - hlen, clen);
        return;
    }
    if (clen < 0 || clen > CLIP_MAX) { text(c, 413, "too large\n"); return; }
    if (c->inlen < hlen + clen) return;     /* body still arriving */
    route(c, method, path, c->in + hlen, (int)clen);
}

static void flush(struct conn *c)
{
    while (c->out && c->outpos < c->outlen) {
        ssize_t w = send(c->fd, c->out + c->outpos, c->outlen - c->outpos, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno == EAGAIN) return;
        if (w <= 0) break;
        c->outpos += w;
    }
    while (c->out && c->dl && c->dlrem > 0) {
        ssize_t w = sendfile(c->fd, c->dlfd, NULL, c->dlrem < 65536 ? c->dlrem : 65536);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno == EAGAIN) return;
        if (w <= 0) break;
        c->dlrem -= w;
        c->t0 = http_last_ms = now_ms();
    }
    if (c->out) closeconn(c);
}

void http_handle(int fd, short revents)
{
    if (lfd < 0) return;
    if (fd == lfd) {
        int nfd;
        while ((nfd = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0) {
            struct conn *c = NULL;
            for (int i = 0; i < NCONN; i++) if (cs[i].fd < 0) { c = &cs[i]; break; }
            if (!c) { close(nfd); continue; }
            memset(c, 0, sizeof *c);
            c->fd = nfd; c->t0 = now_ms();
        }
        return;
    }
    struct conn *c = NULL;
    for (int i = 0; i < NCONN; i++) if (cs[i].fd == fd) c = &cs[i];
    if (!c) return;
    if (c->out) { flush(c); return; }
    if (revents & (POLLERR | POLLNVAL)) { closeconn(c); return; }
    if (c->up) { up_recv(c); if (c->fd >= 0 && c->out) flush(c); return; }
    for (;;) {
        if (c->inlen + 4096 + 1 > c->incap) {
            int cap = c->incap ? c->incap * 2 : 8192;
            char *np = cap > HDR_MAX + CLIP_MAX + 8192 ? NULL : realloc(c->in, cap);
            if (!np) { closeconn(c); return; }
            c->in = np; c->incap = cap;
        }
        ssize_t r = recv(c->fd, c->in + c->inlen, 4096, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == EAGAIN) break;
        if (r <= 0) { closeconn(c); return; }
        c->inlen += r;
        c->in[c->inlen] = 0;
        process(c);
        if (c->out || c->up) break;
    }
    if (c->up) up_recv(c);
    if (c->fd >= 0 && c->out) flush(c);
}
