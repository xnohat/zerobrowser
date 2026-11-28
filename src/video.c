/* Native video player. A page's video URL is resolved with yt-dlp, then
 * ffmpeg decodes it (hardware H.264 decoder when possible), scales to the
 * 320x170 screen and pipes raw RGB565 frames to us while it plays the sound
 * through PulseAudio itself. Much lighter than playing video inside the page. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "zb.h"

#define FPS 25
enum { V_IDLE, V_UPDATE, V_RESOLVE, V_PLAY, V_PAUSE, V_ERROR };
static int st = V_IDLE;
static pid_t ypid = -1, fpid = -1;
static int yfd = -1, ffd = -1;
static char ybuf[16384];
static int ylen;
static char page[2048], title[256], vurl[8192], aurl[8192], vcodec[64];
static double duration, start_pos, seek_to = -1;
static long frames, seek_at, osd_until, started_ms, err_since, play_t0, paused_at;
static uint16_t *frame;
static size_t flen;
static int hw_ok = -1, tried_sw, osd_pinned, updated, have_frame, restarts;
static char errmsg[300];

int video_active(void) { return st != V_IDLE; }

int video_is_url(const char *u)
{
    return strstr(u, "youtube.com/watch") || strstr(u, "youtube.com/shorts/") || strstr(u, "youtu.be/") ||
           strstr(u, "youtube.com/live/");
}

static void kill_child(pid_t *p, int *fd)
{
    if (*fd >= 0) { close(*fd); *fd = -1; }
    if (*p > 0) { kill(-*p, SIGKILL); kill(*p, SIGKILL); waitpid(*p, NULL, 0); *p = -1; }
}

static pid_t spawn(char *const argv[], int *outfd, const char *logname)
{
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC)) return -1;
    pid_t p = fork();
    if (p < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (p == 0) {
        setpgid(0, 0);
        char lp[700];
        snprintf(lp, sizeof lp, "%s/%s", zb_datadir(), logname);
        int lf = open(lp, O_WRONLY | O_CREAT | O_TRUNC, 0644), nul = open("/dev/null", O_RDONLY);
        dup2(nul, 0); dup2(pfd[1], 1); if (lf >= 0) dup2(lf, 2);
        signal(SIGPIPE, SIG_DFL);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    *outfd = pfd[0];
    return p;
}

static void read_log(const char *name)
{
    char p[700], line[300];
    snprintf(p, sizeof p, "%s/%s", zb_datadir(), name);
    FILE *f = fopen(p, "r");
    errmsg[0] = 0;
    if (!f) return;
    while (fgets(line, sizeof line, f))           /* keep the last meaningful line */
        if (strlen(line) > 3) { line[strcspn(line, "\n")] = 0; snprintf(errmsg, sizeof errmsg, "%s", line); }
    fclose(f);
}

static int log_has(const char *name, const char *needle)
{
    char p[700], line[400];
    int hit = 0;
    snprintf(p, sizeof p, "%s/%s", zb_datadir(), name);
    FILE *f = fopen(p, "r");
    while (f && !hit && fgets(line, sizeof line, f)) hit = strstr(line, needle) != NULL;
    if (f) fclose(f);
    return hit;
}

static void fail(const char *log, const char *what)
{
    read_log(log);
    if (!*errmsg) snprintf(errmsg, sizeof errmsg, "%s", what);
    st = V_ERROR;
    err_since = now_ms();
}

static void draw_center(const char *a, const char *b, const char *c)
{
    fb_fill(0, 0, fb_w, fb_h, 0);
    fb_textn(F_MD, 8, 40, fb_w - 8, a, C_ACC, 0);
    if (b) {
        int cols = (fb_w - 16) / F_SM->w, len = strlen(b), y = 62;
        for (int off = 0; off < len && y < fb_h - 24; off += cols, y += 12) {
            char line[80];
            snprintf(line, sizeof line, "%.*s", cols, b + off);
            fb_textn(F_SM, 8, y, fb_w - 8, line, C_FG, 0);
        }
    }
    if (c) fb_textn(F_TINY, 8, fb_h - 12, fb_w, c, C_DIM, 0);
    fb_flush(0, fb_h);
}

static const char *ytdlp(void)
{
    static char p[600];
    const char *e = getenv("ZB_YTDLP");
    if (e) return e;
    const char *h = getenv("HOME");
    snprintf(p, sizeof p, "%s/.local/bin/yt-dlp", h ? h : "");
    if (access(p, X_OK) == 0) return p;
    snprintf(p, sizeof p, "%s/yt-dlp", zb_datadir());
    if (access(p, X_OK) == 0) return p;
    return "yt-dlp";
}

int video_available(void)
{
    const char *y = ytdlp();
    if (strchr(y, '/')) return access(y, X_OK) == 0;
    const char *path = getenv("PATH");
    char buf[700];
    for (const char *p = path ? path : "/usr/bin:/bin"; *p; ) {
        const char *e = strchr(p, ':');
        int n = e ? (int)(e - p) : (int)strlen(p);
        snprintf(buf, sizeof buf, "%.*s/%s", n, p, y);
        if (access(buf, X_OK) == 0) return 1;
        p += n + (e ? 1 : 0);
    }
    return 0;
}

static void start_resolve(void);
/* YouTube changes often and an old yt-dlp stops working, so keep a private
 * copy in ~/.local/bin fresh: weekly before playing, and right away when
 * resolving fails (then retry once). Skipped when ZB_YTDLP pins a binary. */
static void stamp_path(char *p, int n) { snprintf(p, n, "%s/ytdlp-updated", zb_datadir()); }

static int update_due(long age)
{
    if (getenv("ZB_YTDLP")) return 0;
    char p[700];
    struct stat sb;
    stamp_path(p, sizeof p);
    return stat(p, &sb) != 0 || time(NULL) - sb.st_mtime > age;
}

static void start_update(void)
{
    char p[700];
    stamp_path(p, sizeof p);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);   /* stamp the attempt, success or not */
    if (fd >= 0) close(fd);
    updated = 1;
    char *argv[] = { "/bin/sh", "-c",
        "B=\"$HOME/.local/bin/yt-dlp\"; mkdir -p \"${B%/*}\"; "
        "if [ -x \"$B\" ] && \"$B\" -U >&2; then exit 0; fi; "
        "python3 -c 'import sys,urllib.request as u; open(sys.argv[2],\"wb\").write(u.urlopen(sys.argv[1],timeout=90).read())' "
        "https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp \"$B.new\" "
        "&& chmod 755 \"$B.new\" && \"$B.new\" --version >&2 && mv -f \"$B.new\" \"$B\"; R=$?; rm -f \"$B.new\"; exit $R",
        NULL };
    ylen = 0;
    ypid = spawn(argv, &yfd, "yt-dlp-update.log");
    if (ypid < 0) { start_resolve(); return; }
    st = V_UPDATE;
    started_ms = now_ms();
}

static void start_resolve(void)
{
    ylen = 0;
    /* Newer yt-dlp needs a JavaScript runtime for YouTube (node is on the image);
     * older builds do not know the option. The answer is cached per yt-dlp binary. */
    const char *fmt = "18/bv*[vcodec^=avc1][height<=360]+ba[ext=m4a]/bv*[vcodec^=avc1][height<=480]+ba/"
                      "b[vcodec^=avc1][height<=480]/b[height<=480]/bv*[height<=480]+ba/b";
    char *argv[] = { "/bin/sh", "-c",
        "Y=\"$1\"; C=\"$2/ytdlp-jsrt\"; shift 2; P=$(command -v \"$Y\"); "
        "if [ ! -f \"$C\" ] || [ \"$P\" -nt \"$C\" ]; then "
        "if \"$Y\" --help 2>/dev/null | grep -q -- --js-runtimes; then echo 1; else echo 0; fi > \"$C\"; fi; "
        "if [ \"$(cat \"$C\")\" = 1 ] && command -v node >/dev/null; then exec \"$Y\" --js-runtimes node \"$@\"; fi; "
        "exec \"$Y\" \"$@\"",
        "sh", (char *)ytdlp(), (char *)zb_datadir(), "--no-warnings", "--no-playlist", "--socket-timeout", "15", "-f", (char *)fmt,
        "--print", "%(duration)s", "--print", "%(title).120s", "--print", "%(vcodec)s", "--print", "urls",
        page, NULL };
    ypid = spawn(argv, &yfd, "yt-dlp.log");
    if (ypid < 0) { fail("yt-dlp.log", "cannot run yt-dlp"); return; }
    st = V_RESOLVE;
    started_ms = now_ms();
    draw_center("Loading video...", *title ? title : page, "Esc cancel");
}

int video_open(const char *page_url, const char *direct_url, const char *t)
{
    video_close();
    if (!frame) frame = malloc((size_t)fb_w * fb_h * 2);
    if (!frame) return -1;
    snprintf(page, sizeof page, "%s", page_url);
    snprintf(title, sizeof title, "%s", t ? t : "");
    duration = 0; start_pos = 0; frames = 0; seek_to = -1; tried_sw = 0; osd_pinned = 0; have_frame = 0; restarts = 0;
    vurl[0] = aurl[0] = vcodec[0] = 0;
    if (direct_url) { snprintf(vurl, sizeof vurl, "%s", direct_url); }
    updated = 0;
    if (update_due(7 * 24 * 3600)) start_update();
    else start_resolve();
    return st == V_ERROR ? -1 : 0;
}

static void start_ffmpeg(double pos)
{
    kill_child(&fpid, &ffd);
    char ss[32], vf[300];
    snprintf(ss, sizeof ss, "%.2f", pos);
    snprintf(vf, sizeof vf, "fps=%d,scale=%d:%d:force_original_aspect_ratio=decrease:flags=fast_bilinear,"
             "pad=%d:%d:(ow-iw)/2:(oh-ih)/2,format=rgb565le", FPS, fb_w, fb_h, fb_w, fb_h);
    char *a[64];
    int n = 0;
    a[n++] = "ffmpeg"; a[n++] = "-hide_banner"; a[n++] = "-loglevel"; a[n++] = "error"; a[n++] = "-nostdin";
    int hls = strstr(vurl, ".m3u8") != NULL;
    int is_http = !strncmp(vurl, "http", 4);
    if (is_http && !hls) { a[n++] = "-reconnect"; a[n++] = "1"; a[n++] = "-reconnect_streamed"; a[n++] = "1"; a[n++] = "-reconnect_delay_max"; a[n++] = "4"; }
    char hwp[700];
    snprintf(hwp, sizeof hwp, "%s/hwdec-off", zb_datadir());
    if (hw_ok < 0) hw_ok = access(hwp, F_OK) != 0;     /* remembered: e.g. gpu_mem too small */
    int use_hw = hw_ok && !tried_sw && (!*vcodec || !strncmp(vcodec, "avc", 3) || !strncmp(vcodec, "h264", 4));
    if (use_hw && getenv("ZB_HWDEC") && !strcmp(getenv("ZB_HWDEC"), "0")) use_hw = 0;
    if (use_hw) { a[n++] = "-c:v"; a[n++] = "h264_v4l2m2m"; }
    else { a[n++] = "-threads"; a[n++] = "3"; }
    if (pos > 0) { a[n++] = "-ss"; a[n++] = ss; }
    a[n++] = "-i"; a[n++] = vurl;
    if (*aurl) {
        if (is_http && !hls) { a[n++] = "-reconnect"; a[n++] = "1"; a[n++] = "-reconnect_streamed"; a[n++] = "1"; }
        if (pos > 0) { a[n++] = "-ss"; a[n++] = ss; }
        a[n++] = "-i"; a[n++] = aurl;
    }
    a[n++] = "-map"; a[n++] = "0:v:0"; a[n++] = "-vf"; a[n++] = vf;
    a[n++] = "-f"; a[n++] = "rawvideo"; a[n++] = "pipe:1";
    a[n++] = "-map"; a[n++] = *aurl ? "1:a:0" : "0:a:0?";
    a[n++] = "-ac"; a[n++] = "2"; a[n++] = "-f"; a[n++] = "pulse"; a[n++] = "-name"; a[n++] = "zerobrowser";
    a[n++] = "-stream_name"; a[n++] = "video"; a[n++] = "default";
    a[n] = NULL;
    fpid = spawn(a, &ffd, "ffmpeg.log");
    start_pos = pos;
    frames = 0;
    flen = 0;
    play_t0 = 0;
    started_ms = now_ms();
    st = V_PLAY;
    if (fpid < 0) fail("ffmpeg.log", "cannot run ffmpeg");
}

static void parse_resolved(void)
{
    char *lines[8] = {0};
    int n = 0;
    ybuf[ylen] = 0;
    for (char *s = strtok(ybuf, "\n"); s && n < 8; s = strtok(NULL, "\n")) lines[n++] = s;
    if (n < 4) { fail("yt-dlp.log", "yt-dlp found no playable video"); return; }
    duration = atof(lines[0]);
    if (*lines[1] && strcmp(lines[1], "NA")) snprintf(title, sizeof title, "%s", lines[1]);
    snprintf(vcodec, sizeof vcodec, "%s", lines[2]);
    snprintf(vurl, sizeof vurl, "%s", lines[3]);
    if (n > 4) snprintf(aurl, sizeof aurl, "%s", lines[4]);
    start_ffmpeg(0);
}

static double position(void) { return start_pos + (double)frames / FPS; }
static long next_due(void) { return play_t0 + frames * 1000 / FPS; }

static void fmt_time(char *b, int n, double s)
{
    int t = (int)s;
    if (t >= 3600) snprintf(b, n, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
    else snprintf(b, n, "%d:%02d", t / 60, t % 60);
}

static void draw_osd(void)
{
    char a[16], b[16], line[48];
    double pos = seek_to >= 0 ? seek_to : position();
    fmt_time(a, sizeof a, pos);
    fmt_time(b, sizeof b, duration);
    fb_blend(0, 0, fb_w, 12, 0);
    fb_textn(F_SM, 2, 0, fb_w - 2, title, C_FG, TRANSPARENT);
    if (st == V_PAUSE) {     /* big play symbol so it is obvious how to continue */
        int cx = fb_w / 2, cy = fb_h / 2 - 8;
        fb_blend(cx - 22, cy - 22, 44, 44, 0);
        for (int r = 0; r < 28; r++) fb_fill(cx - 9, cy - 14 + r, (r < 14 ? r : 27 - r) * 24 / 14 + 1, 1, C_FG);
    }
    fb_blend(0, fb_h - 27, fb_w, 27, 0);
    fb_keybar(2, fb_h - 27, fb_w, st == V_PAUSE ? "Space:@pplay Z:@<10s C:@>10s X:-1min F:+1min Esc:@xexit"
                                                : "Space:@Ppause Z:@<10s C:@>10s X:-1min F:+1min Esc:@xexit", 0);
    snprintf(line, sizeof line, "%s%s / %s", st == V_PAUSE ? "PAUSED  " : seek_to >= 0 ? "SEEK  " : "", a, duration > 0 ? b : "live");
    fb_textn(F_SM, 3, fb_h - 15, fb_w, line, st == V_PAUSE ? C_YEL : C_FG, TRANSPARENT);
    fb_fill(0, fb_h - 2, fb_w, 2, 0x4208);
    if (duration > 0) fb_fill(0, fb_h - 2, (int)(fb_w * (pos / duration > 1 ? 1 : pos / duration)), 2, C_RED);
}

static void show_frame(void)
{
    fb_blit(0, 0, fb_w, fb_h, frame, fb_w);
    if (osd_pinned || now_ms() < osd_until || st == V_PAUSE || seek_to >= 0) draw_osd();
    fb_flush(0, fb_h);
}

int video_fds(int *fds, short *ev, int max)
{
    int n = 0;
    if (yfd >= 0 && n < max) { fds[n] = yfd; ev[n++] = POLLIN; }
    if (ffd >= 0 && n < max && st == V_PLAY && (flen || !frames || now_ms() >= next_due())) { fds[n] = ffd; ev[n++] = POLLIN; }
    return n;
}

void video_handle(int fd)
{
    if (fd == yfd) {
        for (;;) {
            ssize_t r = read(yfd, ybuf + ylen, sizeof ybuf - 1 - ylen);
            if (r > 0) { ylen += r; if (st == V_UPDATE) ylen = 0; if (ylen >= (int)sizeof ybuf - 1) break; continue; }
            if (r < 0 && errno == EAGAIN) return;
            if (r < 0 && errno == EINTR) continue;
            break;
        }
        int status = 0;
        close(yfd); yfd = -1;
        waitpid(ypid, &status, 0); ypid = -1;
        if (st == V_UPDATE) start_resolve();
        else if (WIFEXITED(status) && WEXITSTATUS(status) == 0) parse_resolved();
        else if (!updated && update_due(600)) start_update();     /* maybe YouTube changed: update, retry */
        else fail("yt-dlp.log", "yt-dlp failed");
        return;
    }
    if (fd == ffd) {
        size_t fsz = (size_t)fb_w * fb_h * 2;
        int got = 0;
        for (;;) {
            ssize_t r = read(ffd, (char *)frame + flen, fsz - flen);
            if (r > 0) {
                flen += r;
                if (flen == fsz) {
                    long now = now_ms();
                    if (!have_frame) osd_until = now_ms() + 5000;   /* show the controls once */
                    flen = 0; frames++; got = 1; have_frame = 1;
                    /* first frame, or fell behind (network/CPU): re-anchor the clock instead of rushing */
                    if (frames == 1 || now > next_due() + 200) play_t0 = now - (frames - 1) * 1000 / FPS;
                    break;
                }
                continue;
            }
            if (r < 0 && errno == EINTR) continue;
            if (r < 0 && errno == EAGAIN) break;
            /* EOF: ffmpeg finished or failed */
            int status = 0;
            close(ffd); ffd = -1;
            waitpid(fpid, &status, 0); fpid = -1;
            if (frames == 0 && !tried_sw && !(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
                tried_sw = 1;                       /* hardware decoder refused: retry in software */
                hw_ok = 0;
                if (log_has("ffmpeg.log", "v4l2m2m")) {
                    char hwp[700];
                    snprintf(hwp, sizeof hwp, "%s/hwdec-off", zb_datadir());
                    int hf = open(hwp, O_WRONLY | O_CREAT, 0644);
                    if (hf >= 0) close(hf);
                }
                start_ffmpeg(start_pos);
                return;
            }
            if (frames && restarts < 3 && (duration <= 0 || position() < duration - 5) && !(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
                restarts++;                         /* connection dropped (e.g. long pause): continue from here */
                start_ffmpeg(position());
                return;
            }
            if (duration > 0 && position() < duration - 5 && !(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
                fail("ffmpeg.log", "playback stopped");
                return;
            }
            video_close();
            return;
        }
        if (got && st == V_PLAY) show_frame();
    }
}

int video_timeout(void)
{
    if (st == V_UPDATE || st == V_RESOLVE || st == V_ERROR) return 250;
    if (seek_to >= 0) { long d = seek_at - now_ms(); return d < 0 ? 0 : (int)d; }
    int to = -1;
    if (st == V_PLAY && !frames) to = 250;                    /* buffering indicator */
    else if (st == V_PLAY && ffd >= 0 && !flen) { long d = next_due() - now_ms(); to = d < 0 ? 0 : (int)d; }
    if (osd_until) { long d = osd_until - now_ms(); if (d < 0) d = 0; if (to < 0 || d < to) to = (int)d; }
    return to;
}

void video_tick(void)
{
    long now = now_ms();
    if (st == V_UPDATE || st == V_RESOLVE) {
        static const char spin[] = "|/-\\";
        char b[64];
        snprintf(b, sizeof b, "%s %c  %lds", st == V_UPDATE ? "Updating yt-dlp..." : "Loading video...", spin[(now / 250) % 4], (now - started_ms) / 1000);
        draw_center(b, *title ? title : page, "Esc cancel");
        return;
    }
    if (st == V_ERROR) {
        draw_center("Cannot play this video", errmsg, "Esc back.  Logs: ~/.local/share/zerobrowser/");
        return;
    }
    if (seek_to >= 0 && now >= seek_at) {
        double t = seek_to;
        seek_to = -1;
        start_ffmpeg(t);
        osd_until = now + 2500;
        return;
    }
    if (st == V_PLAY && !frames && now - started_ms > 600) {
        char b[48];
        snprintf(b, sizeof b, "Buffering... %lds", (now - started_ms) / 1000);
        if (!have_frame) { draw_center(b, *title ? title : page, "Esc back"); return; }
        fb_blit(0, 0, fb_w, fb_h, frame, fb_w);
        fb_blend(0, fb_h / 2 - 10, fb_w, 20, 0);
        fb_textn(F_MD, 8, fb_h / 2 - 8, fb_w, b, C_YEL, TRANSPARENT);
        fb_flush(0, fb_h);
        return;
    }
    if (osd_until && now >= osd_until) { osd_until = 0; if (st == V_PAUSE || st == V_PLAY) show_frame(); }
}

static void seek(double delta)
{
    double base = seek_to >= 0 ? seek_to : position();
    double t = base + delta;
    if (t < 0) t = 0;
    if (duration > 0 && t > duration - 3) t = duration - 3;
    seek_to = t;
    seek_at = now_ms() + 600;
    osd_until = now_ms() + 3000;
    if (flen == 0 && frames) show_frame();
}

int video_key(struct keyev k)
{
    int c = k.key;
    if (st == V_IDLE) return 0;
    if (c == 27 || c == 127 || c == 'q' || c == '\b') { video_close(); return 1; }
    if (st == V_UPDATE || st == V_RESOLVE || st == V_ERROR) return 1;
    switch (c) {
    case ' ': case '\r': case 'k':
        /* freeze ffmpeg instead of killing it: reopening a YouTube stream on a slow
         * link takes tens of seconds, SIGCONT resumes instantly */
        if (st == V_PLAY && frames && fpid > 0) {
            kill(-fpid, SIGSTOP);
            paused_at = now_ms();
            st = V_PAUSE;
            show_frame();
        } else if (st == V_PAUSE) {
            if (fpid > 0) {
                kill(-fpid, SIGCONT);
                play_t0 += now_ms() - paused_at;
                st = V_PLAY;
                osd_until = now_ms() + 1500;
                show_frame();
            } else start_ffmpeg(position());
        }
        break;
    case 'z': case K_LEFT: case 'j': seek(-10); break;
    case 'c': case K_RIGHT: case 'l': seek(10); break;
    case 'f': case K_UP: seek(60); break;
    case 'x': case K_DOWN: seek(-60); break;
    case K_HOME: case '0': seek(-1e9); break;
    case 'i': case 'o': osd_pinned = !osd_pinned; show_frame(); break;
    default: osd_until = now_ms() + 3000; if (frames) show_frame(); break;
    }
    return 1;
}

void video_close(void)
{
    kill_child(&ypid, &yfd);
    kill_child(&fpid, &ffd);
    st = V_IDLE;
    seek_to = -1;
    osd_until = 0;
    free(frame);
    frame = NULL;
    flen = 0;
}
