/* Chromium DevTools protocol over --remote-debugging-pipe (fd 3 in, fd 4 out,
 * NUL-separated JSON). No sockets, no websocket framing. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include "zb.h"

#define NPEND 512
static struct { int id; cdp_cb cb; long ctx; } pend[NPEND];
static int wfd = -1, rfd = -1, pid = -1, next_id = 1;
static char *rbuf; static size_t rlen, rcap;

/* Hosts that only serve ads/tracking: resolved to nothing so no request,
 * no memory, no CPU is spent on them. */
static const char *const adhosts[] = {
    "*.doubleclick.net", "*.googlesyndication.com", "*.googleadservices.com", "*.google-analytics.com",
    "*.googletagmanager.com", "*.googletagservices.com", "*.adservice.google.com", "*.2mdn.net",
    "*.adnxs.com", "*.criteo.com", "*.criteo.net", "*.taboola.com", "*.outbrain.com", "*.scorecardresearch.com",
    "*.quantserve.com", "*.amazon-adsystem.com", "*.moatads.com", "*.rubiconproject.com", "*.pubmatic.com",
    "*.openx.net", "*.casalemedia.com", "*.adsrvr.org", "*.hotjar.com", "*.mixpanel.com", "*.segment.io",
    "*.newrelic.com", "*.nr-data.net", "*.chartbeat.com", "*.yieldmo.com", "*.smartadserver.com",
    "*.teads.tv", "*.bidswitch.net", "*.adform.net", "*.mgid.com", "*.zedo.com", "*.popads.net",
    "*.propellerads.com", "*.exoclick.com", "*.media.net", "*.connect.facebook.net", "*.analytics.tiktok.com",
    "*.ads-twitter.com", "*.static.ads-twitter.com", "*.ads.linkedin.com", "*.clarity.ms", "*.adcolony.com",
    "*.unityads.unity3d.com", "*.admicro.vn", "*.eclick.vn", "*.adtimaserver.vn", "*.ambientplatform.vn",
};

int cdp_fd(void) { return rfd; }
int cdp_pid(void) { return pid; }

int cdp_start(const char *profile, int vw, int vh)
{
    int in[2], out[2];
    if (pipe2(in, O_CLOEXEC) || pipe2(out, O_CLOEXEC)) return -1;
    char rules[4096] = "--host-resolver-rules=", tmp[64];
    for (unsigned i = 0; i < sizeof adhosts / sizeof adhosts[0]; i++) {
        snprintf(tmp, sizeof tmp, "%sMAP %s ~NOTFOUND", i ? "," : "", adhosts[i]);
        strncat(rules, tmp, sizeof rules - strlen(rules) - 1);
    }
    char ud[600], ws[64], ua[256];
    snprintf(ud, sizeof ud, "--user-data-dir=%s", profile);
    snprintf(ws, sizeof ws, "--window-size=%d,%d", vw, vh);
    snprintf(ua, sizeof ua, "--user-agent=Mozilla/5.0 (Linux; Android 14; K) AppleWebKit/537.36 "
             "(KHTML, like Gecko) Chrome/156.0.0.0 Mobile Safari/537.36");
    /* ZB_CDP_PORT: also expose DevTools on 127.0.0.1:PORT for external tools
     * (tools/zbctl.py). Off by default: any local process could drive the page. */
    char dbg[48] = "--no-sandbox";
    const char *port = getenv("ZB_CDP_PORT");
    if (port && atoi(port) > 0) snprintf(dbg, sizeof dbg, "--remote-debugging-port=%d", atoi(port));
    const char *bin = getenv("ZB_CHROME");
    if (!bin) bin = "/usr/lib/chromium/chromium-headless-shell";
    pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        dup2(in[0], 3); dup2(out[1], 4);
        int nul = open("/dev/null", O_RDWR);
        const char *log = getenv("ZB_CHROME_LOG");
        int lf = log ? open(log, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;
        dup2(nul, 0); dup2(lf >= 0 ? lf : nul, 1); dup2(lf >= 0 ? lf : nul, 2);
        /* if the kernel has to kill something, let it be the page, not the UI */
        int o = open("/proc/self/oom_score_adj", O_WRONLY);
        if (o >= 0) { if (write(o, "1000", 4)) {} close(o); }
        signal(SIGPIPE, SIG_DFL);
        const char *extra = getenv("ZB_CHROME_FLAGS");
        execl(bin, bin, extra && *extra ? extra : "--no-sandbox", "--remote-debugging-pipe", dbg, "--no-zygote", ud, ws, ua, rules,
              "--in-process-gpu", "--disable-gpu", "--renderer-process-limit=1", "--process-per-site",
              "--enable-low-end-device-mode", "--num-raster-threads=1", "--hide-scrollbars",
              "--disable-features=site-per-process,IsolateOrigins,Translate,OptimizationHints,MediaRouter,"
              "BackForwardCache,SpareRendererForSitePerProcess,AutofillServerCommunication,"
              "CertificateTransparencyComponentUpdater,InterestFeedContentSuggestions,PrivacySandboxSettings4,"
              "OptimizationGuideModelDownloading,NetworkTimeServiceQuerying,FedCm,"
              "AudioServiceOutOfProcess,AudioServiceSandbox,GlobalMediaControls",
              "--enable-features=NetworkServiceInProcess2", "--disable-blink-features=AutomationControlled",
              "--disable-dev-shm-usage", "--disable-background-networking", "--disable-component-update",
              "--disable-domain-reliability", "--disable-breakpad", "--disable-sync", "--disable-default-apps",
              "--disable-extensions", "--disable-client-side-phishing-detection", "--disable-speech-api",
              "--no-first-run", "--no-pings", "--force-color-profile=srgb",
              "--autoplay-policy=user-gesture-required",
              "--disk-cache-size=33554432", "--media-cache-size=4194304",
              "--js-flags=--max-old-space-size=112 --optimize-for-size --lazy",
              "about:blank", (char *)NULL);
        _exit(127);
    }
    close(in[0]); close(out[1]);
    wfd = in[1]; rfd = out[0];
    fcntl(rfd, F_SETFL, O_NONBLOCK);
    return 0;
}

int cdp_call(const char *session, cdp_cb cb, long ctx, const char *method, const char *fmt, ...)
{
    char *params = NULL, *msg = NULL;
    va_list ap;
    va_start(ap, fmt);
    if (vasprintf(&params, fmt, ap) < 0) params = NULL;
    va_end(ap);
    if (!params || wfd < 0) { free(params); return -1; }
    int id = next_id++;
    int n = session && *session
        ? asprintf(&msg, "{\"id\":%d,\"sessionId\":\"%s\",\"method\":\"%s\",\"params\":{%s}}", id, session, method, params)
        : asprintf(&msg, "{\"id\":%d,\"method\":\"%s\",\"params\":{%s}}", id, method, params);
    free(params);
    if (n < 0) return -1;
    if (cb) {
        int slot = id % NPEND;
        pend[slot].id = id; pend[slot].cb = cb; pend[slot].ctx = ctx;
    }
    int off = 0;
    n++;                        /* include the terminating NUL */
    while (off < n) {
        ssize_t w = write(wfd, msg + off, n - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        off += w;
    }
    free(msg);
    return id;
}

int cdp_pump(void (*on_event)(const char *method, const char *msg, const char *session))
{
    for (;;) {
        if (rcap - rlen < 65536) {
            size_t nc = rcap ? rcap * 2 : 262144;
            char *nb = realloc(rbuf, nc);
            if (!nb) return -1;
            rbuf = nb; rcap = nc;
        }
        ssize_t r = read(rfd, rbuf + rlen, rcap - rlen - 1);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == EAGAIN) break;
        if (r <= 0) return -1;
        rlen += r;
    }
    size_t start = 0;
    for (size_t i = 0; i < rlen; i++) {
        if (rbuf[i]) continue;
        char *msg = rbuf + start;
        start = i + 1;
        const char *idv = js_get(msg, "id");
        if (idv) {
            int id = (int)js_num(idv, 0), slot = id % NPEND;
            if (pend[slot].id == id && pend[slot].cb) {
                cdp_cb cb = pend[slot].cb;
                pend[slot].cb = NULL;
                cb(msg, pend[slot].ctx);
            }
        } else {
            char method[64], sess[64] = "";
            js_str(js_get(msg, "method"), method, sizeof method);
            js_str(js_get(msg, "sessionId"), sess, sizeof sess);
            on_event(method, msg, sess);
        }
    }
    memmove(rbuf, rbuf + start, rlen - start);
    rlen -= start;
    /* give back the big buffer after a burst of large frames */
    if (rlen == 0 && rcap > 1048576) { free(rbuf); rbuf = NULL; rcap = 0; }
    return 0;
}

void cdp_stop(void)
{
    if (pid > 0) {
        cdp_call(NULL, NULL, 0, "Browser.close", "");
        for (int i = 0; i < 30; i++) {
            if (waitpid(pid, NULL, WNOHANG) == pid) { pid = -1; break; }
            usleep(50000);
        }
        if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); }
    }
    pid = -1;
    if (wfd >= 0) close(wfd);
    if (rfd >= 0) close(rfd);
    wfd = rfd = -1;
    rlen = 0;
    memset(pend, 0, sizeof pend);
}

/* immediate stop, no goodbye: used when memory is about to run out */
void cdp_kill(void)
{
    if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); pid = -1; }
    cdp_stop();
}
