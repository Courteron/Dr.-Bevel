// NetDemo: internet from an app (API version 2).
//   R: download a text page with net_get (HTTP/HTTPS)       S: raw TCP socket (an HTTP request by hand)
//   Esc: quit.  Join a Wi-Fi network first in the Network program.
#include <stdio.h>
#include <string.h>
#include "bevel.h"

#define BUFSZ 3000

static const bevel_api_t *os;
static char *buf;
static char status[96] = "Press R (net_get) or S (socket)";

static void show(void)
{
    os->clear(BV_RGB(0, 0, 1));
    os->fill(0, 0, 420, 16, BV_RGB(2, 2, 2));
    os->text(4, 2, status, BV_FONT_UI, BV_RGB(0, 0, 0));
    int y = 20;
    const char *p = buf;
    while (*p && y < 300) {
        char ln[70];
        int n = 0;
        while (*p && *p != '\n' && n < 68) { if (*p != '\r') ln[n++] = (*p >= ' ' && *p < 127) ? *p : '.'; p++; }
        ln[n] = 0;
        if (*p == '\n') p++;
        os->text(4, y, ln, BV_FONT_MONO, BV_RGB(3, 3, 3));
        y += 14;
    }
    os->flush();
}

static void do_get(void)
{
    int http = 0;
    snprintf(status, sizeof(status), "Downloading...");
    show();
    int n = os->net_get("http://wttr.in/?0AT", buf, BUFSZ, &http);
    if (n < 0) snprintf(status, sizeof(status), "net_get failed: %d (no Wi-Fi? open Network)", n);
    else snprintf(status, sizeof(status), "net_get: HTTP %d, %d bytes", http, n);
    if (n < 0) buf[0] = 0;
}

static void do_socket(void)
{
    snprintf(status, sizeof(status), "Connecting to example.com:80...");
    show();
    int s = os->sock_open("example.com", 80, 8000);
    if (s < 0) { snprintf(status, sizeof(status), "sock_open failed: %d", s); buf[0] = 0; return; }
    const char *req = "GET / HTTP/1.0\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    os->sock_send(s, req, (int)strlen(req));
    int total = 0;
    for (;;) {
        int n = os->sock_recv(s, buf + total, BUFSZ - 1 - total, 5000);
        if (n <= 0) break;                       // 0 = nothing for 5 s, <0 = closed by the server
        total += n;
        if (total >= BUFSZ - 1) break;
    }
    buf[total] = 0;
    os->sock_close(s);
    snprintf(status, sizeof(status), "socket: %d bytes received", total);
}

int app_main(const bevel_api_t *api, const char *arg)
{
    os = api;
    if (os->version < 2) return 1;
    if (os->win_open("Net demo", 420, 310) != 0) return 1;
    buf = os->alloc(BUFSZ);
    if (!buf) return 1;
    buf[0] = 0;
    char ssid[34], ip[20];
    int st = os->net_status(ssid, sizeof(ssid), ip, sizeof(ip));
    snprintf(buf, BUFSZ, st == BV_NET_CONNECTED ? "Wi-Fi: %s\nAddress: %s" : "Wi-Fi is not connected.\nOpen Network in the Bevel menu.", ssid, ip);
    for (;;) {
        show();
        bv_event_t e;
        if (!os->event(&e, 200)) continue;
        if (e.type == BV_CLOSE) return 0;
        if (e.type != BV_KEY_DOWN) continue;
        if (e.key == BV_K_ESC) return 0;
        if (e.key == BV_K_R) do_get();
        if (e.key == BV_K_S) do_socket();
    }
}
