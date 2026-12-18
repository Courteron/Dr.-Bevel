// Bevel Write: a very small word processor. White page on a grey desk, word wrap, plain text files (.txt).
// Keys: arrows, Home/End, PgUp/PgDn, Enter, Backspace, Del, Ctrl+N / O / S. Click to place the caret.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "fsutil.h"
#include "esp_heap_caps.h"

#define CAP 32768
#define MAXL 2048
#define LH 16
#define ST_H 18
#define PAGE_TOP 8

#define COL_BLACK 0x00
#define COL_WHITE 0x3F
#define COL_DESK  0x15
#define COL_FACE  0x2A

typedef struct {
    window_t *win;
    widget_t *cv;
    char *buf;
    int *ls;                 // start offset of every wrapped line
    int len, cur, top, nl, tw, want;
    bool mono;
    char file[160];
} wr_t;

enum { WC_NEW = 1, WC_OPEN, WC_SAVE, WC_SAVEAS, WC_EXIT, WC_MONO, WC_ABOUT };

static window_t *s_win;

static int fnt(const wr_t *d) { return d->mono ? FONT_MONO : FONT_UI; }
static int chw(const wr_t *d, char c) { char b[2] = {c, 0}; return gfx_text_w(b, 1, fnt(d)); }
static int vis_lines(const wr_t *d) { int v = (d->cv->r.h - ST_H - PAGE_TOP - 20) / LH; return v < 1 ? 1 : v; }

static void layout(wr_t *d)
{
    int pw = d->cv->r.w - 24;
    if (pw > 460) pw = 460;
    d->tw = pw - 28;
    int n = 0, lw = 0, start = 0;
    d->ls[n++] = 0;
    for (int i = 0; i < d->len && n < MAXL - 1; i++) {
        char c = d->buf[i];
        if (c == '\n') { d->ls[n++] = i + 1; start = i + 1; lw = 0; continue; }
        int w = chw(d, c);
        if (lw + w > d->tw && i > start) {
            int brk = i;
            for (int j = i; j > start; j--) if (d->buf[j - 1] == ' ') { brk = j; break; }
            d->ls[n++] = brk;
            start = brk;
            lw = 0;
            for (int j = brk; j < i; j++) lw += chw(d, d->buf[j]);
        }
        lw += w;
    }
    d->nl = n;
}

static int line_of(const wr_t *d, int off)
{
    for (int k = d->nl - 1; k > 0; k--) if (d->ls[k] <= off) return k;
    return 0;
}

static int line_end(const wr_t *d, int k)
{
    int e = k + 1 < d->nl ? d->ls[k + 1] : d->len;
    if (e > d->ls[k] && d->buf[e - 1] == '\n') e--;
    return e;
}

static int xoff(const wr_t *d, int k, int off)
{
    int x = 0;
    for (int i = d->ls[k]; i < off; i++) x += chw(d, d->buf[i]);
    return x;
}

static int off_at(const wr_t *d, int k, int x)
{
    int acc = 0, e = line_end(d, k);
    for (int i = d->ls[k]; i < e; i++) {
        int w = chw(d, d->buf[i]);
        if (acc + w / 2 > x) return i;
        acc += w;
    }
    return e;
}

static void refresh(wr_t *d)
{
    layout(d);
    int k = line_of(d, d->cur), v = vis_lines(d);
    if (k < d->top) d->top = k;
    if (k >= d->top + v) d->top = k - v + 1;
    if (d->top < 0) d->top = 0;
    ui_invalidate(d->cv);
}

static void title(wr_t *d)
{
    char t[200];
    const char *f = d->file[0] ? strrchr(d->file, '/') : NULL;
    snprintf(t, sizeof(t), "Bevel Write - %s", f ? f + 1 : d->file[0] ? d->file : "Document1");
    wm_set_title(d->win, t);
}

static void paint(widget_t *w, gfx_t *g)
{
    wr_t *d = w->win->user;
    int W = w->r.w, H = w->r.h;
    int pw = W - 24;
    if (pw > 460) pw = 460;
    int px = (W - pw) / 2, py = PAGE_TOP, ph = H - ST_H - PAGE_TOP;
    gfx_fill(g, 0, 0, W, H, COL_DESK);
    gfx_fill(g, px + 3, py + 3, pw, ph, COL_BLACK);        // page shadow
    gfx_fill(g, px, py, pw, ph, COL_WHITE);
    gfx_frame(g, px, py, pw, ph, COL_BLACK);

    int v = vis_lines(d), ck = line_of(d, d->cur);
    gfx_state_t st;
    gfx_save(g, &st);
    if (gfx_clip(g, px + 1, py + 1, pw - 2, ph - 2)) {
        for (int i = 0; i < v + 1 && d->top + i < d->nl; i++) {
            int k = d->top + i, y = py + 10 + i * LH, n = line_end(d, k) - d->ls[k];
            if (n > 0) gfx_text(g, px + 14, y, d->buf + d->ls[k], n, fnt(d), COL_BLACK);
            if (k == ck && ui_caret_on()) gfx_vline(g, px + 14 + xoff(d, k, d->cur), y, LH - 2, COL_BLACK);
        }
    }
    gfx_restore(g, &st);

    int words = 0;
    bool in = false;
    for (int i = 0; i < d->len; i++) {
        bool sp = d->buf[i] == ' ' || d->buf[i] == '\n';
        if (!sp && !in) words++;
        in = !sp;
    }
    char t[64];
    gfx_fill(g, 0, H - ST_H, W, ST_H, COL_FACE);
    ui_draw_sunken(g, 2, H - ST_H + 1, 120, ST_H - 3);
    snprintf(t, sizeof(t), "Page %d", ck / 40 + 1);
    gfx_text(g, 8, H - ST_H + 4, t, -1, FONT_UI, COL_BLACK);
    ui_draw_sunken(g, 126, H - ST_H + 1, 150, ST_H - 3);
    snprintf(t, sizeof(t), "Words %d   Ln %d  Col %d", words, ck + 1, d->cur - d->ls[ck] + 1);
    gfx_text(g, 132, H - ST_H + 4, t, -1, FONT_UI, COL_BLACK);
}

static void wr_command(window_t *w, int cmd);

static void insert(wr_t *d, char c)
{
    if (d->len >= CAP - 1) return;
    memmove(d->buf + d->cur + 1, d->buf + d->cur, d->len - d->cur);
    d->buf[d->cur++] = c;
    d->len++;
}

static void move_line(wr_t *d, int dk)
{
    int k = line_of(d, d->cur);
    if (d->want < 0) d->want = xoff(d, k, d->cur);
    k += dk;
    if (k < 0 || k >= d->nl) return;
    d->cur = off_at(d, k, d->want);
}

static bool cv_key(widget_t *w, const event_t *e)
{
    wr_t *d = w->win->user;
    bool vertical = false;
    if ((e->mods & MOD_CTRL) && !(e->mods & MOD_ALT)) {
        int cmd = e->key == K_N ? WC_NEW : e->key == K_O ? WC_OPEN : e->key == K_S ? WC_SAVE : 0;
        if (cmd) { wr_command(w->win, cmd); return true; }
    }
    switch (e->key) {
    case K_ENTER: insert(d, '\n'); break;
    case K_BKSP:  if (d->cur > 0) { memmove(d->buf + d->cur - 1, d->buf + d->cur, d->len - d->cur); d->cur--; d->len--; } break;
    case K_DEL:   if (d->cur < d->len) { memmove(d->buf + d->cur, d->buf + d->cur + 1, d->len - d->cur - 1); d->len--; } break;
    case K_LEFT:  if (d->cur > 0) d->cur--; break;
    case K_RIGHT: if (d->cur < d->len) d->cur++; break;
    case K_UP:    move_line(d, -1); vertical = true; break;
    case K_DOWN:  move_line(d, 1); vertical = true; break;
    case K_PGUP:  for (int i = 0; i < vis_lines(d); i++) move_line(d, -1); vertical = true; break;
    case K_PGDN:  for (int i = 0; i < vis_lines(d); i++) move_line(d, 1); vertical = true; break;
    case K_HOME:  d->cur = d->ls[line_of(d, d->cur)]; break;
    case K_END:   d->cur = line_end(d, line_of(d, d->cur)); break;
    default:
        if ((e->mods & (MOD_CTRL | MOD_ALT)) || (unsigned char)e->chs[0] < 32 || (unsigned char)e->chs[0] > 126) return false;
        for (const char *c = e->chs; *c; c++) if ((unsigned char)*c >= 32 && (unsigned char)*c <= 126) insert(d, *c);
        break;
    }
    if (!vertical) d->want = -1;
    refresh(d);
    return true;
}

static void cv_mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    wr_t *d = w->win->user;
    if (type != EV_MOUSE_DOWN || btn != BTN_LEFT) return;
    int pw = w->r.w - 24;
    if (pw > 460) pw = 460;
    int px = (w->r.w - pw) / 2;
    int k = d->top + (y - PAGE_TOP - 10) / LH;
    if (y < PAGE_TOP + 10) k = d->top;
    if (k >= d->nl) k = d->nl - 1;
    if (k < 0) k = 0;
    d->cur = off_at(d, k, x - px - 14);
    d->want = -1;
    ui_invalidate(w);
}

static const canvas_ops_t cv_ops = {paint, cv_key, cv_mouse};

static const menu_item_t m_file[] = {
    {"&New\tCtrl+N", WC_NEW, NULL, NULL, 0}, {"&Open...\tCtrl+O", WC_OPEN, NULL, NULL, 0}, {"&Save\tCtrl+S", WC_SAVE, NULL, NULL, 0},
    {"Save &As...", WC_SAVEAS, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0}, {"E&xit", WC_EXIT, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_fmt[] = {{"&Monospace font", WC_MONO, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0}};
static const menu_item_t m_help[] = {{"&About Bevel Write", WC_ABOUT, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0}};
static const menu_item_t m_bar[] = {{"&File", 0, m_file, NULL, 0}, {"F&ormat", 0, m_fmt, NULL, 0}, {"&Help", 0, m_help, NULL, 0}, {NULL, 0, NULL, NULL, 0}};

static bool load_file(wr_t *d, const char *path)
{
    int n;
    char *t = fs_read_all(path, &n);
    if (!t) return false;
    d->len = 0;
    for (int i = 0; i < n && d->len < CAP - 1; i++) if (t[i] != '\r') d->buf[d->len++] = t[i];
    free(t);
    d->cur = d->top = 0;
    d->want = -1;
    strlcpy(d->file, path, sizeof(d->file));
    title(d);
    refresh(d);
    return true;
}

static void save_as(wr_t *d)
{
    char path[160];
    strlcpy(path, d->file, sizeof(path));
    if (!file_dialog(d->win, true, "Save as", path, sizeof(path))) return;
    const char *base = strrchr(path, '/') ? strrchr(path, '/') : path;
    if (!strchr(base, '.') && strlen(path) + 5 < sizeof(path)) strcat(path, ".txt");
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(d->buf, 1, d->len, f) == (size_t)d->len;
    if (f) ok = fclose(f) == 0 && ok;
    if (ok) { strlcpy(d->file, path, sizeof(d->file)); title(d); }
    else msgbox(d->win, "Bevel Write", "The file could not be saved.", MB_ERROR, MB_OK);
}

static void wr_command(window_t *w, int cmd)
{
    wr_t *d = w->user;
    char path[160];
    switch (cmd) {
    case WC_NEW: d->len = d->cur = d->top = 0; d->want = -1; d->file[0] = 0; title(d); break;
    case WC_OPEN:
        strlcpy(path, d->file, sizeof(path));
        if (file_dialog(w, false, "Open", path, sizeof(path)) && !load_file(d, path)) msgbox(w, "Bevel Write", "The file could not be opened.", MB_ERROR, MB_OK);
        break;
    case WC_SAVE:
        if (d->file[0]) {
            FILE *f = fopen(d->file, "wb");
            bool ok = f && fwrite(d->buf, 1, d->len, f) == (size_t)d->len;
            if (f) ok = fclose(f) == 0 && ok;
            if (!ok) msgbox(w, "Bevel Write", "The file could not be saved.", MB_ERROR, MB_OK);
        } else save_as(d);
        break;
    case WC_SAVEAS: save_as(d); break;
    case WC_EXIT: wm_close(w); return;
    case WC_MONO: d->mono = !d->mono; break;
    case WC_ABOUT: msgbox(w, "About Bevel Write", "Bevel Write 1.0\nA very small word processor (plain text files).", MB_INFO, MB_OK); break;
    }
    refresh(d);
}

static void wr_resize(window_t *w)
{
    wr_t *d = w->user;
    ui_set_rect(d->cv, 0, 0, wm_client_w(w), wm_client_h(w));
    refresh(d);
}

static void wr_destroy(window_t *w)
{
    wr_t *d = w->user;
    free(d->buf);
    free(d->ls);
    free(d);
    s_win = NULL;
}

void app_write(const char *arg)
{
    if (s_win && wm_valid(s_win)) {
        wm_activate(s_win);
        if (arg && arg[0]) load_file(s_win->user, arg);
        return;
    }
    wr_t *d = calloc(1, sizeof(wr_t));
    if (!d) return;
    d->buf = heap_caps_calloc(1, CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!d->buf) d->buf = calloc(1, CAP);
    d->ls = malloc(sizeof(int) * MAXL);
    if (!d->buf || !d->ls) { free(d->buf); free(d->ls); free(d); return; }
    d->want = -1;
    window_t *w = wm_create("Bevel Write - Document1", 520, 380, WIN_RESIZABLE);
    w->icon = &icon16_app;
    w->user = d;
    w->on_command = wr_command;
    w->on_resize = wr_resize;
    w->on_destroy = wr_destroy;
    d->win = w;
    s_win = w;
    wm_set_menubar(w, m_bar);
    d->cv = ui_canvas(w, 0, 0, wm_client_w(w), wm_client_h(w), &cv_ops, true);
    w->focus = d->cv;
    layout(d);
    if (arg && arg[0]) load_file(d, arg);
    wm_show(w);
}
