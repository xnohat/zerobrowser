/* Tiny single-threaded HTTP server for the web clipboard page.
 * It only exists while the user has switched it on, runs inside the main poll
 * loop, and every request must carry the random token shown in the QR code.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "zb.h"

#include "page.h"   /* generated from src/page.html by the Makefile */

#define NCONN 8
#define HDR_MAX 8192
#define PREVIEW 32768       /* bytes of each entry sent in the list */
#define CONN_TIMEOUT 15000

struct conn { int fd; char *in; int inlen, incap; char *out; int outlen, outpos; long t0; };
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
                    : code == 413 ? "Payload Too Large" : "Bad Request";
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
    sb_str(&s, "{\"lang\":\""); sb_str(&s, "en"); sb_str(&s, "\",\"items\":[");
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
    else text(c, 404, "not found\n");
}

static void process(struct conn *c)
{
    char *end = memmem(c->in, c->inlen, "\r\n\r\n", 4);
    if (!end) {
        if (c->inlen >= HDR_MAX) text(c, 400, "bad request\n");
        return;
    }
    int hlen = end - c->in + 4, clen = 0;
    *end = 0;
    char *cl = strcasestr(c->in, "\nContent-Length:");
    if (cl) clen = atoi(cl + 16);
    *end = '\r';
    if (clen < 0 || clen > CLIP_MAX) { text(c, 413, "too large\n"); return; }
    if (c->inlen < hlen + clen) return;     /* body still arriving */
    char method[8], path[256];
    *end = 0;
    if (sscanf(c->in, "%7s %255s", method, path) != 2 || path[0] != '/') { text(c, 400, "bad request\n"); return; }
    route(c, method, path, c->in + hlen, clen);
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
    }
    process(c);
    if (c->out) flush(c);
}
