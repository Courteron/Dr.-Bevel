// FTP server (see ftpd.h). Plain BSD sockets, so the same code runs on lwIP and, for the tests, on a PC (-DFTPD_HOST).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include "ftpd.h"
#ifdef FTPD_HOST
#include <pthread.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#define FTP_ALLOC(n) malloc(n)
#define SLEEP_MS(ms) usleep((ms) * 1000)
#else
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "os.h"
#include "fsutil.h"
#include "hw.h"
#include "usb_storage.h"
#define FTP_ALLOC(n) heap_caps_malloc((n), MALLOC_CAP_SPIRAM)
#define SLEEP_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms))
#endif

char ftpd_user[33] = "bevel", ftpd_pass[33] = "";
int ftpd_autostart;

#define IDLE_S 300               // a silent control connection is closed after this
#define DATA_WAIT_S 15           // wait for the data connection / a stalled transfer
#define BUF_SZ (16 * 1024)
#define PATH_MAX_V 300

static ftpd_vol_t s_vols[4];
static int s_nvols;
#ifndef FTPD_HOST
static const ftpd_vol_t s_default_vols[] = {{"disk", DISK_ROOT}, {"usb", USB_ROOT}, {"sd", SD_ROOT}};
#endif
static volatile bool s_run, s_quit;
static volatile int s_state;     // 0 stopped, 1 listening, 2 client
static int s_port = 21;
static char s_status[80] = "Not running";

void ftpd_set_volumes(const ftpd_vol_t *v, int n)
{
    s_nvols = n > 4 ? 4 : n;
    for (int i = 0; i < s_nvols; i++) s_vols[i] = v[i];
}

// ------------------------------------------------------------------------------------------------ paths

// Joins cwd and arg into a normalised absolute virtual path ("/disk/a/b"); ".." never goes above "/".
static void vnorm(const char *cwd, const char *arg, char *out, int n)
{
    char tmp[2 * PATH_MAX_V];
    if (arg[0] == '/') snprintf(tmp, sizeof(tmp), "%s", arg);
    else snprintf(tmp, sizeof(tmp), "%s/%s", cwd, arg);
    int len = 0;
    out[0] = 0;
    const char *p = tmp;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *e = strchr(p, '/');
        int cl = e ? (int)(e - p) : (int)strlen(p);
        if (cl == 1 && p[0] == '.') { /* stay */ }
        else if (cl == 2 && p[0] == '.' && p[1] == '.') { while (len > 0 && out[len - 1] != '/') len--; if (len > 0) len--; out[len] = 0; }
        else if (len + 1 + cl < n) { out[len++] = '/'; memcpy(out + len, p, cl); len += cl; out[len] = 0; }
        p += cl;
    }
    if (!out[0]) strcpy(out, "/");
}

// 0: real path in out; 1: the virtual root; -1: no such volume
static int vreal(const char *v, char *out, int n)
{
    if (!strcmp(v, "/")) return 1;
    const char *p = v + 1, *e = strchr(p, '/');
    int cl = e ? (int)(e - p) : (int)strlen(p);
    for (int i = 0; i < s_nvols; i++) {
        if ((int)strlen(s_vols[i].name) == cl && !strncasecmp(s_vols[i].name, p, cl)) {
            snprintf(out, n, "%s%s", s_vols[i].path, e ? e : "");
            return 0;
        }
    }
    return -1;
}

static bool vol_mounted(int i) { struct stat st; return stat(s_vols[i].path, &st) == 0 && S_ISDIR(st.st_mode); }
static bool is_volume_root(const char *v) { return v[0] == '/' && v[1] && !strchr(v + 1, '/'); }

// ------------------------------------------------------------------------------------------------ session

typedef struct {
    int c, pasv;
    char cwd[PATH_MAX_V], rnfr[PATH_MAX_V], user[40];
    bool authed;
    int fails;
    long rest;
    char in[1024];
    int inlen;
} sess_t;

static int send_all(int fd, const void *buf, int n)
{
    const char *p = buf;
    while (n > 0) {
        fd_set wf; FD_ZERO(&wf); FD_SET(fd, &wf);
        struct timeval tv = {DATA_WAIT_S, 0};
        if (select(fd + 1, NULL, &wf, NULL, &tv) <= 0) return -1;
        int k = send(fd, p, n, 0);
        if (k <= 0) return -1;
        p += k; n -= k;
    }
    return 0;
}

static void reply(sess_t *s, const char *fmt, ...)
{
    char b[PATH_MAX_V + 120];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(b) - 3) n = sizeof(b) - 3;
    b[n++] = '\r'; b[n++] = '\n';
    send_all(s->c, b, n);
}

// One command line, without the line end. 1 = got one, 0 = closed, -1 = idle too long or the server is stopping.
static int read_line(sess_t *s, char *line, int max)
{
    int idle = 0;
    for (;;) {
        char *nl = memchr(s->in, '\n', s->inlen);
        if (nl) {
            int l = (int)(nl - s->in), keep = l;
            while (keep > 0 && s->in[keep - 1] == '\r') keep--;
            if (keep >= max) keep = max - 1;
            memcpy(line, s->in, keep); line[keep] = 0;
            memmove(s->in, nl + 1, s->inlen - l - 1);
            s->inlen -= l + 1;
            return 1;
        }
        if (s->inlen >= (int)sizeof(s->in)) s->inlen = 0;            // a line that long is not a command: drop it
        fd_set rf; FD_ZERO(&rf); FD_SET(s->c, &rf);
        struct timeval tv = {1, 0};
        int r = select(s->c + 1, &rf, NULL, NULL, &tv);
        if (s_quit) return -1;
        if (r == 0) { if (++idle >= IDLE_S) return -1; continue; }
        if (r < 0) return 0;
        int k = recv(s->c, s->in + s->inlen, sizeof(s->in) - s->inlen, 0);
        if (k <= 0) return 0;
        s->inlen += k; idle = 0;
    }
}

static void close_pasv(sess_t *s) { if (s->pasv >= 0) { close(s->pasv); s->pasv = -1; } }

static void do_pasv(sess_t *s, bool ext)
{
    close_pasv(s);
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) { reply(s, "425 Cannot open a data port."); return; }
    struct sockaddr_in a, me;
    socklen_t l = sizeof(me);
    getsockname(s->c, (struct sockaddr *)&me, &l);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET; a.sin_addr.s_addr = me.sin_addr.s_addr; a.sin_port = 0;
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(ls, 1) < 0) { close(ls); reply(s, "425 Cannot open a data port."); return; }
    l = sizeof(a);
    getsockname(ls, (struct sockaddr *)&a, &l);
    s->pasv = ls;
    int port = ntohs(a.sin_port);
    unsigned ip = ntohl(me.sin_addr.s_addr);
    if (ext) reply(s, "229 Entering Extended Passive Mode (|||%d|)", port);
    else reply(s, "227 Entering Passive Mode (%u,%u,%u,%u,%d,%d)", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, port >> 8, port & 255);
}

static int data_open(sess_t *s)
{
    if (s->pasv < 0) { reply(s, "425 Use PASV or EPSV first."); return -1; }
    fd_set rf; FD_ZERO(&rf); FD_SET(s->pasv, &rf);
    struct timeval tv = {DATA_WAIT_S, 0};
    int d = -1;
    if (select(s->pasv + 1, &rf, NULL, NULL, &tv) > 0) d = accept(s->pasv, NULL, NULL);
    close_pasv(s);
    if (d < 0) reply(s, "425 No data connection.");
    return d;
}

static void fmt_list_line(char *out, int n, const char *name, const struct stat *st)
{
    static const char *const mon[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    struct tm tm;
    time_t t = st->st_mtime, now = time(NULL);
    localtime_r(&t, &tm);
    char when[32];
    if (now > 1704067200 && t > now - 180 * 86400 && t < now + 86400) snprintf(when, sizeof(when), "%s %2d %02d:%02d", mon[tm.tm_mon], tm.tm_mday, tm.tm_hour, tm.tm_min);
    else snprintf(when, sizeof(when), "%s %2d  %04d", mon[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900);
    snprintf(out, n, "%s 1 bevel bevel %10lld %s %s\r\n", S_ISDIR(st->st_mode) ? "drwxr-xr-x" : "-rw-r--r--", (long long)(S_ISDIR(st->st_mode) ? 0 : st->st_size), when, name);
}

static void do_list(sess_t *s, const char *arg, bool names_only)
{
    while (arg[0] == '-') { while (*arg && *arg != ' ') arg++; while (*arg == ' ') arg++; }      // "-a", "-l": ignored
    char v[PATH_MAX_V], real[PATH_MAX_V + 8];
    vnorm(s->cwd, arg, v, sizeof(v));
    int r = vreal(v, real, sizeof(real));
    DIR *d = NULL;
    struct stat st;
    if (r == 0) {
        if (stat(real, &st) != 0) { reply(s, "550 No such file or directory."); return; }
        if (S_ISDIR(st.st_mode)) { d = opendir(real); if (!d) { reply(s, "550 Cannot read the folder."); return; } }
    } else if (r < 0) { reply(s, "550 No such file or directory."); return; }
    reply(s, "150 Here comes the listing.");
    int dc = data_open(s);
    if (dc < 0) { if (d) closedir(d); return; }
    char line[PATH_MAX_V + 120];
    int bad = 0;
    if (r == 1) {
        for (int i = 0; i < s_nvols && !bad; i++) {
            if (!vol_mounted(i)) continue;
            memset(&st, 0, sizeof(st)); st.st_mode = S_IFDIR; st.st_mtime = time(NULL);
            if (names_only) snprintf(line, sizeof(line), "%s\r\n", s_vols[i].name); else fmt_list_line(line, sizeof(line), s_vols[i].name, &st);
            bad = send_all(dc, line, (int)strlen(line));
        }
    } else if (d) {
        struct dirent *e;
        while (!bad && (e = readdir(d)) != NULL) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char full[PATH_MAX_V * 2];
            snprintf(full, sizeof(full), "%s/%s", real, e->d_name);
            if (names_only) snprintf(line, sizeof(line), "%s\r\n", e->d_name);
            else { if (stat(full, &st) != 0) continue; fmt_list_line(line, sizeof(line), e->d_name, &st); }
            bad = send_all(dc, line, (int)strlen(line));
        }
        closedir(d);
    } else {                                                       // a single file
        const char *base = strrchr(v, '/') + 1;
        if (names_only) snprintf(line, sizeof(line), "%s\r\n", base); else fmt_list_line(line, sizeof(line), base, &st);
        bad = send_all(dc, line, (int)strlen(line));
    }
    close(dc);
    reply(s, bad ? "426 Transfer aborted." : "226 Listing sent.");
}

static void do_retr(sess_t *s, const char *arg)
{
    char v[PATH_MAX_V], real[PATH_MAX_V + 8];
    vnorm(s->cwd, arg, v, sizeof(v));
    struct stat st;
    if (vreal(v, real, sizeof(real)) != 0 || stat(real, &st) != 0 || S_ISDIR(st.st_mode)) { reply(s, "550 No such file."); return; }
    int f = open(real, O_RDONLY);
    if (f < 0) { reply(s, "550 Cannot open the file."); return; }
    if (s->rest > 0) lseek(f, s->rest, SEEK_SET);
    s->rest = 0;
    char *buf = FTP_ALLOC(BUF_SZ);
    if (!buf) { close(f); reply(s, "451 Not enough memory."); return; }
    reply(s, "150 Sending %lld bytes.", (long long)st.st_size);
    int dc = data_open(s), bad = dc < 0;
    while (!bad) {
        int k = read(f, buf, BUF_SZ);
        if (k < 0) { bad = 1; break; }
        if (k == 0) break;
        bad = send_all(dc, buf, k);
    }
    if (dc >= 0) close(dc);
    close(f); free(buf);
    if (dc >= 0) reply(s, bad ? "426 Transfer aborted." : "226 Transfer complete.");
}

static void do_stor(sess_t *s, const char *arg, bool append)
{
    char v[PATH_MAX_V], real[PATH_MAX_V + 8];
    vnorm(s->cwd, arg, v, sizeof(v));
    if (vreal(v, real, sizeof(real)) != 0 || is_volume_root(v)) { reply(s, "553 Cannot write here."); return; }
    int f = open(real, O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0666);
    if (f < 0) { reply(s, "553 Cannot create the file."); return; }
    char *buf = FTP_ALLOC(BUF_SZ);
    if (!buf) { close(f); reply(s, "451 Not enough memory."); return; }
    reply(s, "150 Ready to receive.");
    int dc = data_open(s), bad = dc < 0, full = 0;
    while (!bad) {
        fd_set rf; FD_ZERO(&rf); FD_SET(dc, &rf);
        struct timeval tv = {DATA_WAIT_S, 0};
        if (select(dc + 1, &rf, NULL, NULL, &tv) <= 0) { bad = 1; break; }
        int k = recv(dc, buf, BUF_SZ, 0);
        if (k < 0) { bad = 1; break; }
        if (k == 0) break;
        if (write(f, buf, k) != k) { bad = 1; full = 1; break; }
        if (s_quit) { bad = 1; break; }
    }
    if (dc >= 0) close(dc);
    if (close(f) != 0 && !bad) { bad = 1; full = 1; }
    free(buf);
    if (dc >= 0) reply(s, bad ? (full ? "452 Disk full or write error." : "426 Transfer aborted.") : "226 Transfer complete.");
}

static bool ctl_eq(const char *a, const char *b)       // same text, same time whatever the first difference
{
    size_t la = strlen(a), lb = strlen(b);
    unsigned d = (unsigned)(la ^ lb);
    for (size_t i = 0; i < la && i < lb; i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

// Handles one command; returns false to end the session.
static bool command(sess_t *s, char *line)
{
    char *arg = line;
    while (*arg && *arg != ' ') arg++;
    char cmd[8] = "";
    int cl = (int)(arg - line);
    if (cl > 0 && cl < (int)sizeof(cmd)) { for (int i = 0; i < cl; i++) cmd[i] = (line[i] >= 'a' && line[i] <= 'z') ? line[i] - 32 : line[i]; cmd[cl] = 0; }
    while (*arg == ' ') arg++;
    if (!strcmp(cmd, "QUIT")) { reply(s, "221 Goodbye."); return false; }
    if (!strcmp(cmd, "USER")) { strlcpy(s->user, arg, sizeof(s->user)); s->authed = false; reply(s, "331 Password required."); return true; }
    if (!strcmp(cmd, "PASS")) {
        if (ftpd_pass[0] && ctl_eq(s->user, ftpd_user) && ctl_eq(arg, ftpd_pass)) { s->authed = true; reply(s, "230 Logged in."); return true; }
        SLEEP_MS(1000);                                              // slows guessing down
        if (++s->fails >= 3) { reply(s, "421 Too many failures."); return false; }
        reply(s, "530 Login incorrect.");
        return true;
    }
    if (!strcmp(cmd, "SYST")) { reply(s, "215 UNIX Type: L8"); return true; }
    if (!strcmp(cmd, "NOOP")) { reply(s, "200 OK."); return true; }
    if (!strcmp(cmd, "OPTS")) { reply(s, "200 OK."); return true; }
    if (!strcmp(cmd, "FEAT")) { { static const char feat[] = "211-Features:\r\n UTF8\r\n SIZE\r\n MDTM\r\n REST STREAM\r\n EPSV\r\n211 End\r\n"; send_all(s->c, feat, (int)sizeof(feat) - 1); } return true; }
    if (!s->authed) { reply(s, "530 Please log in first."); return true; }

    char v[PATH_MAX_V], real[PATH_MAX_V + 8];
    struct stat st;
    if (!strcmp(cmd, "PWD") || !strcmp(cmd, "XPWD")) { reply(s, "257 \"%s\" is the current folder.", s->cwd); return true; }
    if (!strcmp(cmd, "CWD") || !strcmp(cmd, "XCWD") || !strcmp(cmd, "CDUP") || !strcmp(cmd, "XCUP")) {
        vnorm(s->cwd, cmd[1] == 'D' || cmd[2] == 'U' ? ".." : arg, v, sizeof(v));
        int r = vreal(v, real, sizeof(real));
        if (r == 1 || (r == 0 && stat(real, &st) == 0 && S_ISDIR(st.st_mode))) { strlcpy(s->cwd, v, sizeof(s->cwd)); reply(s, "250 Folder changed."); }
        else reply(s, "550 No such folder.");
        return true;
    }
    if (!strcmp(cmd, "TYPE") || !strcmp(cmd, "MODE") || !strcmp(cmd, "STRU")) { reply(s, "200 OK."); return true; }
    if (!strcmp(cmd, "PASV")) { do_pasv(s, false); return true; }
    if (!strcmp(cmd, "EPSV")) { do_pasv(s, true); return true; }
    if (!strcmp(cmd, "PORT") || !strcmp(cmd, "EPRT")) { reply(s, "502 Active mode is not supported: use passive."); return true; }
    if (!strcmp(cmd, "LIST")) { do_list(s, arg, false); return true; }
    if (!strcmp(cmd, "NLST")) { do_list(s, arg, true); return true; }
    if (!strcmp(cmd, "RETR")) { do_retr(s, arg); return true; }
    if (!strcmp(cmd, "STOR")) { do_stor(s, arg, false); return true; }
    if (!strcmp(cmd, "APPE")) { do_stor(s, arg, true); return true; }
    if (!strcmp(cmd, "REST")) { s->rest = atol(arg); reply(s, "350 Restarting at %ld.", s->rest); return true; }
    if (!strcmp(cmd, "SIZE") || !strcmp(cmd, "MDTM")) {
        vnorm(s->cwd, arg, v, sizeof(v));
        if (vreal(v, real, sizeof(real)) != 0 || stat(real, &st) != 0 || S_ISDIR(st.st_mode)) { reply(s, "550 No such file."); return true; }
        if (cmd[0] == 'S') reply(s, "213 %lld", (long long)st.st_size);
        else { struct tm tm; time_t t = st.st_mtime; gmtime_r(&t, &tm); reply(s, "213 %04d%02d%02d%02d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec); }
        return true;
    }
    if (!strcmp(cmd, "DELE") || !strcmp(cmd, "RMD") || !strcmp(cmd, "XRMD") || !strcmp(cmd, "MKD") || !strcmp(cmd, "XMKD")) {
        vnorm(s->cwd, arg, v, sizeof(v));
        if (vreal(v, real, sizeof(real)) != 0 || is_volume_root(v)) { reply(s, "550 Not allowed here."); return true; }
        bool ok, make = !strcmp(cmd, "MKD") || !strcmp(cmd, "XMKD");
        if (cmd[0] == 'D') ok = unlink(real) == 0;
        else if (make) ok = mkdir(real, 0777) == 0;
        else ok = rmdir(real) == 0;
        if (!ok) reply(s, "550 Failed: %s.", strerror(errno));
        else if (make) reply(s, "257 \"%s\" created.", v);
        else reply(s, "250 Done.");
        return true;
    }
    if (!strcmp(cmd, "RNFR")) {
        vnorm(s->cwd, arg, v, sizeof(v));
        if (vreal(v, real, sizeof(real)) != 0 || is_volume_root(v) || stat(real, &st) != 0) { reply(s, "550 No such file."); s->rnfr[0] = 0; }
        else { strlcpy(s->rnfr, real, sizeof(s->rnfr)); reply(s, "350 Ready for the new name."); }
        return true;
    }
    if (!strcmp(cmd, "RNTO")) {
        vnorm(s->cwd, arg, v, sizeof(v));
        if (!s->rnfr[0]) reply(s, "503 RNFR first.");
        else if (vreal(v, real, sizeof(real)) != 0 || is_volume_root(v) || rename(s->rnfr, real) != 0) reply(s, "550 Rename failed.");
        else reply(s, "250 Renamed.");
        s->rnfr[0] = 0;
        return true;
    }
    reply(s, "502 Command not implemented.");
    return true;
}

static void session(int c)
{
    sess_t *s = calloc(1, sizeof(sess_t));
    if (!s) return;
    s->c = c; s->pasv = -1;
    strcpy(s->cwd, "/");
    s_state = 2;
    snprintf(s_status, sizeof(s_status), "A client is connected");
    reply(s, "220 Bevel OS FTP server.");
    char line[PATH_MAX_V + 40];
    int r;
    while ((r = read_line(s, line, sizeof(line))) > 0) if (!command(s, line)) break;
    close_pasv(s);
    free(s);
}

// ------------------------------------------------------------------------------------------------ server

static void server(void *arg);
#ifdef FTPD_HOST
static void *host_thread(void *a) { server(a); return NULL; }
#endif
static void server(void *arg)
{
    (void)arg;
    while (!s_quit) {
        int ls = socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons((uint16_t)s_port);
        if (ls < 0 || (setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)), bind(ls, (struct sockaddr *)&a, sizeof(a))) < 0 || listen(ls, 1) < 0) {
            if (ls >= 0) close(ls);
            snprintf(s_status, sizeof(s_status), "Cannot listen on port %d (retrying)", s_port);
            s_state = 0;
            for (int i = 0; i < 20 && !s_quit; i++) SLEEP_MS(100);
            continue;
        }
        s_state = 1;
        snprintf(s_status, sizeof(s_status), "Listening on port %d", s_port);
        while (!s_quit) {
            fd_set rf; FD_ZERO(&rf); FD_SET(ls, &rf);
            struct timeval tv = {1, 0};
            int r = select(ls + 1, &rf, NULL, NULL, &tv);
            if (r < 0) break;
            if (r == 0) continue;
            int c = accept(ls, NULL, NULL);
            if (c < 0) break;
            session(c);
            close(c);
            s_state = 1;
            snprintf(s_status, sizeof(s_status), "Listening on port %d", s_port);
        }
        close(ls);
    }
    s_state = 0;
    snprintf(s_status, sizeof(s_status), "Not running");
    s_run = false;
#ifdef FTPD_HOST
    return;
#else
    vTaskDelete(NULL);
#endif
}

bool ftpd_start(int port)
{
    if (s_run || !ftpd_pass[0]) return false;
    if (!s_nvols) {
#ifndef FTPD_HOST
        ftpd_set_volumes(s_default_vols, 3);
#endif
    }
    s_port = port > 0 ? port : 21;
    s_quit = false;
    s_run = true;
#ifdef FTPD_HOST
    pthread_t t;
    if (pthread_create(&t, NULL, host_thread, NULL) != 0) { s_run = false; return false; }
    pthread_detach(t);
#else
    if (xTaskCreatePinnedToCore(server, "ftpd", 6144, NULL, 3, NULL, 0) != pdPASS) { s_run = false; return false; }
#endif
    snprintf(s_status, sizeof(s_status), "Starting...");
    return true;
}

void ftpd_stop(void)
{
    s_quit = true;
    for (int i = 0; i < 60 && s_run; i++) SLEEP_MS(100);
}

bool ftpd_running(void) { return s_run; }
int ftpd_port(void) { return s_port; }
const char *ftpd_status(void) { return s_status; }
void ftpd_net_up(void) { if (ftpd_autostart && !s_run) ftpd_start(21); }
