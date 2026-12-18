// Enlarged picture window. The full picture is fetched and decoded in a worker task (a few seconds on a slow link); until
// it arrives the thumbnail is shown enlarged, so a click always gets an immediate answer.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "wm.h"
#include "os.h"
#include "net.h"
#include "fsutil.h"
#include "png.h"
#include "img_preview.h"

#define URL_MAX 512
#define BAR_H 30
#define PREVIEW_MAX_BYTES (6 * 1024 * 1024)

typedef struct {
    window_t *win;
    widget_t *canvas, *b_pic, *b_link, *b_close;
    char fetch_url[URL_MAX], picture_url[URL_MAX], link_url[URL_MAX];
    uint8_t *thumb; int tw, th;
    uint8_t *px; int pw, ph;
    bool loading;
    char note[120];
    int cw, ch;                                   // canvas size: the largest picture that is decoded
    void (*nav)(const char *);
} prev_t;

typedef struct { int epoch; char url[URL_MAX]; int mw, mh; } job_t;
typedef struct { int epoch, rc, status; img_t im; } res_t;

static prev_t *s_p;
static int s_epoch;                               // bumped whenever the picture shown changes: older results are dropped
static volatile bool s_cancel, s_running;

static void prev_done(void *arg)
{
    res_t *r = arg;
    prev_t *p = s_p;
    if (!p || r->epoch != s_epoch) {
        if (r->rc == IMG_OK) free(r->im.px);
        free(r);
        return;
    }
    p->loading = false;
    if (r->rc == IMG_OK) {
        free(p->px);
        p->px = r->im.px; p->pw = r->im.w; p->ph = r->im.h;
        if (r->im.w != r->im.src_w) snprintf(p->note, sizeof(p->note), "%d x %d, shown at %d x %d%s", r->im.src_w, r->im.src_h, r->im.w, r->im.h, r->im.truncated ? " (incomplete)" : "");
        else snprintf(p->note, sizeof(p->note), "%d x %d%s", r->im.src_w, r->im.src_h, r->im.truncated ? " (incomplete)" : "");
    } else if (r->status < 0) {
        snprintf(p->note, sizeof(p->note), "%s", net_error_text(r->status));
    } else if (r->status >= 400) {
        snprintf(p->note, sizeof(p->note), "The server answered with error %d.", r->status);
    } else {
        snprintf(p->note, sizeof(p->note), "%s", r->rc == -100 ? "Nothing to show." : img_error_text(r->rc));
    }
    free(r);
    ui_invalidate(p->canvas);
}

static void prev_task(void *arg)
{
    job_t *J = arg;
    while (s_running && J->epoch == s_epoch) vTaskDelay(pdMS_TO_TICKS(20));      // the previous load aborts first
    res_t *r = calloc(1, sizeof(res_t));
    if (r) {
        r->epoch = J->epoch; r->rc = -100;
        if (J->epoch == s_epoch) {
            s_running = true; s_cancel = false;
            char *body = NULL;
            int len = 0, st;
            if (!strncmp(J->url, "file://", 7)) { body = fs_read_all(J->url + 7, &len); st = body ? 200 : -2; }
            else { char ctype[48]; st = net_fetch(J->url, &body, &len, ctype, sizeof(ctype), NULL, 0, PREVIEW_MAX_BYTES, &s_cancel, NULL); }
            r->status = st;
            if (st >= 0 && st < 400 && body && len > 8) r->rc = img_decode((uint8_t *)body, len, J->mw, J->mh, 0xFFFFFF, &r->im);
            free(body);
            s_running = false;
        }
        ev_call(prev_done, r);
    }
    free(J);
    vTaskDelete(NULL);
}

static void start_load(prev_t *p)
{
    s_epoch++;
    s_cancel = true;                              // abandons a load of the previous picture
    p->loading = true;
    p->note[0] = 0;
    job_t *J = calloc(1, sizeof(job_t));
    if (!J) { p->loading = false; snprintf(p->note, sizeof(p->note), "Not enough memory."); return; }
    J->epoch = s_epoch; J->mw = p->cw; J->mh = p->ch;
    strlcpy(J->url, p->fetch_url, sizeof(J->url));
    if (xTaskCreatePinnedToCore(prev_task, "prevjob", 8192, J, 3, NULL, SYS_CORE) != pdPASS) {
        free(J);
        p->loading = false;
        snprintf(p->note, sizeof(p->note), "Could not start the loader.");
    }
}

static void paint(widget_t *w, gfx_t *g)
{
    prev_t *p = w->win->user;
    int cw = w->r.w, ch = w->r.h;
    gfx_fill(g, 0, 0, cw, ch, C_BLACK);
    if (p->px) {
        gfx_blit(g, (cw - p->pw) / 2, (ch - p->ph) / 2, p->pw, p->ph, p->px, p->pw);
        return;
    }
    int bottom = ch;
    if (p->thumb && p->tw > 0 && p->th > 0) {
        int z = (cw - 40) / p->tw < (ch - 60) / p->th ? (cw - 40) / p->tw : (ch - 60) / p->th;
        if (z < 1) z = 1;
        int dw = p->tw * z, dh = p->th * z, ox = (cw - dw) / 2, oy = (ch - dh - 24) / 2;
        uint8_t line[VGA_W];
        if (dw <= VGA_W) {
            for (int y = 0; y < p->th; y++) {
                const uint8_t *s = p->thumb + (size_t)y * p->tw;
                for (int x = 0; x < p->tw; x++) for (int k = 0; k < z; k++) line[x * z + k] = s[x];
                for (int k = 0; k < z; k++) gfx_blit(g, ox, oy + y * z + k, dw, 1, line, dw);
            }
        }
        bottom = oy + dh + 8;
    } else bottom = ch / 2 - 8;
    const char *msg = p->loading ? "Loading the picture..." : p->note;
    int n = (int)strlen(msg);
    gfx_text(g, (cw - gfx_text_w(msg, n, FONT_UI)) / 2, bottom, msg, n, FONT_UI, C_WHITE);
}

static bool key(widget_t *w, const event_t *e)
{
    if (!e->down) return false;
    if (e->key == K_ESC) { img_preview_close(); return true; }
    return false;
}

static void mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    if (type == EV_MOUSE_DOWN && btn == BTN_LEFT) img_preview_close();      // a click on the picture puts it away
}
static const canvas_ops_t ops = {paint, key, mouse};

static void go(widget_t *b, const char *which)
{
    prev_t *p = b->win->user;
    void (*nav)(const char *) = p->nav;
    char u[URL_MAX];
    strlcpy(u, which[0] == 'p' ? p->picture_url : p->link_url, sizeof(u));
    img_preview_close();
    if (nav && u[0]) nav(u);
}
static void on_pic(widget_t *b, int c) { go(b, "picture"); }
static void on_link(widget_t *b, int c) { go(b, "link"); }
static void on_close(widget_t *b, int c) { img_preview_close(); }

static void win_destroy(window_t *w)
{
    prev_t *p = w->user;
    s_epoch++;
    s_cancel = true;
    free(p->thumb);
    free(p->px);
    if (s_p == p) s_p = NULL;
    free(p);
}

static void set_content(prev_t *p, const char *fetch_url, const char *title, const uint8_t *thumb, int tw, int th,
                        const char *picture_url, const char *link_url, void (*nav)(const char *))
{
    free(p->thumb); p->thumb = NULL;
    free(p->px); p->px = NULL;
    p->tw = p->th = 0;
    if (thumb && tw > 0 && th > 0) {
        p->thumb = malloc((size_t)tw * th);
        if (p->thumb) { memcpy(p->thumb, thumb, (size_t)tw * th); p->tw = tw; p->th = th; }
    }
    strlcpy(p->fetch_url, fetch_url, sizeof(p->fetch_url));
    strlcpy(p->picture_url, picture_url ? picture_url : fetch_url, sizeof(p->picture_url));
    strlcpy(p->link_url, link_url ? link_url : "", sizeof(p->link_url));
    p->nav = nav;
    ui_enable(p->b_link, p->link_url[0] != 0);
    char t[100];
    snprintf(t, sizeof(t), "%s - Picture", title && title[0] ? title : "Preview");
    wm_set_title(p->win, t);
    start_load(p);
    ui_invalidate(p->canvas);
}

void img_preview_open(const char *fetch_url, const char *title, const uint8_t *thumb, int tw, int th,
                      const char *picture_url, const char *link_url, void (*nav)(const char *url))
{
    if (s_p && wm_valid(s_p->win)) {                         // already open: show the new picture in the same window
        set_content(s_p, fetch_url, title, thumb, tw, th, picture_url, link_url, nav);
        wm_activate(s_p->win);
        return;
    }
    prev_t *p = calloc(1, sizeof(prev_t));
    if (!p) return;
    int ccw = SCR_W - 2 * BORDER_W - 16, cch = DESK_H - TITLE_H - 2 * BORDER_W - 16;
    if (ccw > 560) ccw = 560;
    if (cch > 400) cch = 400;
    p->cw = ccw; p->ch = cch - BAR_H;
    window_t *w = wm_create("Picture", ccw, cch, WIN_DIALOG);
    w->user = p;
    w->on_destroy = win_destroy;
    p->win = w;
    s_p = p;
    p->canvas = ui_canvas(w, 0, 0, p->cw, p->ch, &ops, true);
    p->b_pic = ui_button(w, 4, p->ch + 4, 100, 22, "&Open picture", on_pic);
    p->b_link = ui_button(w, 108, p->ch + 4, 90, 22, "Open &link", on_link);
    p->b_close = ui_button(w, ccw - 74, p->ch + 4, 70, 22, "&Close", on_close);
    set_content(p, fetch_url, title, thumb, tw, th, picture_url, link_url, nav);
    wm_show(w);
    ui_focus(p->canvas);
}

void img_preview_close(void)
{
    if (s_p && wm_valid(s_p->win)) wm_close(s_p->win);
}
