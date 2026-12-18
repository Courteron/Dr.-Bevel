// SdDemo: the external SD card from an app (API version 2).
//   M: mount / unmount    L: list the root folder    W: write /sd/bevel.txt and read it back    Esc: quit
#include <stdio.h>
#include <string.h>
#include "bevel.h"

#define BUFSZ 1500

static const bevel_api_t *os;
static char *buf;
static char status[96] = "M mounts the card";

static void show(void)
{
    os->clear(BV_RGB(0, 0, 1));
    os->fill(0, 0, 360, 16, BV_RGB(2, 2, 2));
    os->text(4, 2, status, BV_FONT_UI, BV_RGB(0, 0, 0));
    int y = 20;
    const char *p = buf;
    while (*p && y < 270) {
        char ln[50];
        int n = 0;
        while (*p && *p != '\n' && n < 48) ln[n++] = *p++;
        ln[n] = 0;
        if (*p == '\n') p++;
        os->text(4, y, ln, BV_FONT_MONO, BV_RGB(3, 3, 3));
        y += 14;
    }
    os->flush();
}

int app_main(const bevel_api_t *api, const char *arg)
{
    os = api;
    if (os->version < 2) return 1;
    if (os->win_open("SD demo", 360, 280) != 0) return 1;
    buf = os->alloc(BUFSZ);
    if (!buf) return 1;
    buf[0] = 0;
    for (;;) {
        show();
        bv_event_t e;
        if (!os->event(&e, 200)) continue;
        if (e.type == BV_CLOSE) return 0;
        if (e.type != BV_KEY_DOWN) continue;
        if (e.key == BV_K_ESC) return 0;
        int total, fr;
        if (e.key == BV_K_M) {                                   // M
            if (os->sd_status(&total, &fr)) { os->sd_unmount(); snprintf(status, sizeof(status), "Unmounted"); }
            else {
                int r = os->sd_mount();
                if (r == 0) { os->sd_status(&total, &fr); snprintf(status, sizeof(status), "Mounted: %d MB, %d MB free", total, fr); }
                else snprintf(status, sizeof(status), "Mount failed (%d): card? wiring? FAT32?", r);
            }
            buf[0] = 0;
        } else if (e.key == BV_K_L) {                            // L
            int n = os->sd_list("/", buf, BUFSZ);
            if (n < 0) snprintf(status, sizeof(status), "Not mounted"); else snprintf(status, sizeof(status), "%d entries in /", n);
        } else if (e.key == BV_K_W) {
            char msg[64];
            snprintf(msg, sizeof(msg), "Hello from Bevel OS, uptime %u ms\n", (unsigned)os->ticks_ms());
            if (os->file_write("/sd/bevel.txt", msg, (int)strlen(msg)) != 0) { snprintf(status, sizeof(status), "Write failed (card mounted?)"); continue; }
            int n = os->file_read("/sd/bevel.txt", buf, BUFSZ - 1);
            if (n < 0) n = 0;
            buf[n] = 0;
            snprintf(status, sizeof(status), "Wrote and read back %d bytes", n);
        }
    }
}
