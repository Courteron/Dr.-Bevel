// Bevel Write: a small word processor in the style of Word 95 (toolbars, ruler, status bar, white page on a grey desk).
// Per-character formatting: font (Sans, Courier, Wide, Narrow), size 8-48, bold, italic, underline, colour. Per-paragraph
// alignment and styles (Normal, Title, Headings...). Selection, clipboard, one-level undo. Files: .bevelwrt (rich), .txt (plain).
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <strings.h>
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "fsutil.h"
#include "esp_heap_caps.h"

#define CAP 32768
#define MAXL 2048
#define TB_H 26
#define TOP (TB_H * 2 + 2)
#define RUL_H 18
#define ST_H 18
#define MX 24                 // page margin (px)

#define COL_BLACK 0x00
#define COL_WHITE 0x3F
#define COL_DESK  0x15
#define COL_FACE  0x2A
#define COL_NAVY  0x20

// attribute word: b0 bold, b1 italic, b2 underline, b3-4 font, b5-7 size, b8-10 colour, b11-12 paragraph alignment (on the '\n')
#define A_B 1
#define A_I 2
#define A_U 4
#define A_FONT(a) (((a) >> 3) & 3)
#define A_SIZE(a) (((a) >> 5) & 7)
#define A_COL(a) (((a) >> 8) & 7)
#define A_AL(a) (((a) >> 11) & 3)
#define A_CHAR 0x7FF
#define MK(font, size, col, fl) ((uint16_t)((fl) | ((font) << 3) | ((size) << 5) | ((col) << 8)))
#define A_DEF MK(0, 1, 0, 0)

static const int k_hpx[8] = {10, 12, 14, 17, 22, 29, 43, 58};     // glyph height for 8 10 12 14 18 24 36 48 pt
static const char *const k_sizes[8] = {"8", "10", "12", "14", "18", "24", "36", "48"};
static const int k_xs[4] = {100, 100, 160, 70};                   // horizontal stretch per family (%)
static const char *const k_fonts[4] = {"Sans", "Courier", "Wide", "Narrow"};
static const uint8_t k_col[8] = {0x00, 0x20, 0x03, 0x08, 0x30, 0x33, 0x28, 0x15};
static const char *const k_colnames[8] = {"Black", "Navy", "Red", "Green", "Blue", "Purple", "Teal", "Grey"};
static const struct { const char *name; uint16_t attr; int al; } k_style[6] = {
    {"Normal", MK(0, 1, 0, 0), 0}, {"Title", MK(0, 5, 1, A_B), 1}, {"Heading 1", MK(0, 4, 1, A_B), 0},
    {"Heading 2", MK(0, 3, 0, A_B), 0}, {"Subtitle", MK(0, 3, 6, A_I), 1}, {"Quote", MK(1, 1, 7, A_I), 0},
};

typedef struct {
    window_t *win;
    widget_t *cv;
    char *buf, *ubuf;
    uint16_t *at, *uat;
    int len, cur, anc, ulen, ucur, top, want, nl, tw, kind;
    int *ls, *ly;
    uint8_t *lh, *la;
    uint16_t *lw;
    uint16_t typing;
    int tail_al;
    bool ruler, drag, uvalid;
    char file[160];
} wr_t;

enum { WC_NEW = 1, WC_OPEN, WC_SAVE, WC_SAVEAS, WC_EXIT, WC_UNDO, WC_CUT, WC_COPY, WC_PASTE, WC_ALL, WC_RULER, WC_BOLD, WC_ITALIC, WC_UNDER,
       WC_ABOUT, WC_STYLEMENU, WC_FONTMENU, WC_SIZEMENU, WC_COLMENU, WC_STYLE = 100, WC_FONT = 110, WC_SIZE = 120, WC_COL = 130, WC_AL = 140 };

static window_t *s_win;
static char *cl_t;                  // clipboard
static uint16_t *cl_a;
static int cl_n;

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

// ---------------------------------------------------------------- glyph metrics and drawing
static int ch_h(uint16_t a) { return k_hpx[A_SIZE(a)]; }

static int ch_adv(uint16_t a, char c)
{
    int n, gi = gfx_glyph(&c, 0, 1, &n), src = A_FONT(a) == 1, sh = src ? 16 : 12;
    int adv = gfx_glyph_adv(src, gi) + ((a & A_B) ? 1 : 0);
    int w = (adv * ch_h(a) * k_xs[A_FONT(a)] + sh * 50) / (sh * 100);
    return w < 1 ? 1 : w;
}

static void draw_char(gfx_t *g, int x, int yb, char c, uint16_t a, uint8_t col)
{
    int n, gi = gfx_glyph(&c, 0, 1, &n), src = A_FONT(a) == 1, sh;
    uint16_t rows[16];
    gfx_glyph_info(src, gi, rows, &sh);
    int H = ch_h(a), xs = k_xs[A_FONT(a)], w = ch_adv(a, c), y0 = yb - H;
    for (int dy = 0; dy < H; dy++) {
        uint32_t bits = rows[dy * sh / H];
        if (!bits) continue;
        if (a & A_B) bits |= bits >> 1;
        int sx = (a & A_I) ? (H - 1 - dy) / 4 : 0, run = -1;
        for (int dx = 0; dx <= w; dx++) {
            bool on = false;
            if (dx < w) { int sc = dx * sh * 100 / (H * xs); on = sc < 16 && ((bits >> (15 - sc)) & 1); }
            if (on && run < 0) run = dx;
            if (!on && run >= 0) { gfx_hline(g, x + sx + run, y0 + dy, dx - run, col); run = -1; }
        }
    }
    if (a & A_U) gfx_hline(g, x, yb + 1, w, col);
}

// ---------------------------------------------------------------- layout
static void span(const wr_t *d, int a, int b, int *w, int *h)
{
    int ww = 0, hh = 0;
    for (int i = a; i < b; i++) { ww += ch_adv(d->at[i], d->buf[i]); hh = imax(hh, ch_h(d->at[i])); }
    *w = ww; *h = hh;
}

static void layout(wr_t *d)
{
    int pw = imin(d->cv->r.w - 24, 470);
    d->tw = pw - 2 * MX;
    int n = 0, start = 0, pst = 0, lw = 0, mh = 0;
    for (int i = 0; i <= d->len && n < MAXL - 2; i++) {
        bool end = i == d->len;
        if (!end && d->buf[i] != '\n') {
            int w = ch_adv(d->at[i], d->buf[i]), h = ch_h(d->at[i]);
            if (lw + w > d->tw && i > start) {
                int brk = i, w1, h1;
                for (int j = i; j > start; j--) if (d->buf[j - 1] == ' ') { brk = j; break; }
                span(d, start, brk, &w1, &h1);
                d->ls[n] = start; d->lw[n] = (uint16_t)w1; d->lh[n] = (uint8_t)(h1 + 4); n++;
                start = brk;
                span(d, start, i, &lw, &mh);
            }
            lw += w;
            mh = imax(mh, h);
            continue;
        }
        uint16_t ta = end ? d->typing : d->at[i];
        d->ls[n] = start; d->lw[n] = (uint16_t)lw; d->lh[n] = (uint8_t)((mh ? mh : ch_h(ta)) + 4); n++;
        int al = end ? d->tail_al : A_AL(d->at[i]);
        for (int k = pst; k < n; k++) d->la[k] = (uint8_t)al;
        start = i + 1; pst = n; lw = 0; mh = 0;
    }
    d->nl = n;
    int y = 0;
    for (int k = 0; k < n; k++) { d->ly[k] = y; y += d->lh[k]; }
    d->ly[n] = y;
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
static int line_x0(const wr_t *d, int k) { int al = d->la[k]; return al == 1 ? (d->tw - d->lw[k]) / 2 : al == 2 ? d->tw - d->lw[k] : 0; }
static int xoff(const wr_t *d, int k, int off) { int x = 0; for (int i = d->ls[k]; i < off; i++) x += ch_adv(d->at[i], d->buf[i]); return x; }

static int off_at(const wr_t *d, int k, int x)    // x relative to the text area
{
    int acc = line_x0(d, k), e = line_end(d, k);
    for (int i = d->ls[k]; i < e; i++) {
        int w = ch_adv(d->at[i], d->buf[i]);
        if (acc + w / 2 > x) return i;
        acc += w;
    }
    return e;
}

static int docy0(const wr_t *d) { return TOP + (d->ruler ? RUL_H : 0); }
static int view_h(const wr_t *d) { int v = d->cv->r.h - docy0(d) - ST_H - 16; return v < 20 ? 20 : v; }

static bool has_sel(const wr_t *d) { return d->anc >= 0 && d->anc != d->cur; }
static void sel_range(const wr_t *d, int *a, int *b) { *a = imin(d->anc, d->cur); *b = imax(d->anc, d->cur); }

static void sync_typing(wr_t *d)     // new text takes the format of the character before the caret
{
    if (d->cur > 0 && d->buf[d->cur - 1] != '\n') d->typing = d->at[d->cur - 1] & A_CHAR;
    else if (d->cur < d->len && d->buf[d->cur] != '\n') d->typing = d->at[d->cur] & A_CHAR;
}

static void refresh(wr_t *d)
{
    layout(d);
    int k = line_of(d, d->cur);
    if (k < d->top) d->top = k;
    while (d->top < k && d->ly[k] + d->lh[k] - d->ly[d->top] > view_h(d)) d->top++;
    ui_invalidate(d->cv);
}

static void title(wr_t *d)
{
    char t[200];
    const char *f = d->file[0] ? strrchr(d->file, '/') : NULL;
    snprintf(t, sizeof(t), "Bevel Write - %s", f ? f + 1 : d->file[0] ? d->file : "Document1");
    wm_set_title(d->win, t);
}

// ---------------------------------------------------------------- editing
static void snap(wr_t *d)
{
    memcpy(d->ubuf, d->buf, d->len);
    memcpy(d->uat, d->at, d->len * sizeof(uint16_t));
    d->ulen = d->len; d->ucur = d->cur; d->uvalid = true;
}

static void undo(wr_t *d)
{
    if (!d->uvalid) return;
    char *tb = d->buf; d->buf = d->ubuf; d->ubuf = tb;
    uint16_t *ta = d->at; d->at = d->uat; d->uat = ta;
    int tl = d->len, tc = d->cur;
    d->len = d->ulen; d->cur = d->ucur; d->ulen = tl; d->ucur = tc;
    d->anc = -1; d->kind = 0;
}

static void del_range(wr_t *d, int a, int b)
{
    memmove(d->buf + a, d->buf + b, d->len - b);
    memmove(d->at + a, d->at + b, (d->len - b) * sizeof(uint16_t));
    d->len -= b - a;
    d->cur = a; d->anc = -1;
}

static void del_sel(wr_t *d)
{
    if (!has_sel(d)) return;
    int a, b;
    sel_range(d, &a, &b);
    del_range(d, a, b);
}

static int para_align(const wr_t *d, int pos)
{
    for (int j = pos; j < d->len; j++) if (d->buf[j] == '\n') return A_AL(d->at[j]);
    return d->tail_al;
}

static void insert(wr_t *d, char c)
{
    if (d->len >= CAP - 1) return;
    memmove(d->buf + d->cur + 1, d->buf + d->cur, d->len - d->cur);
    memmove(d->at + d->cur + 1, d->at + d->cur, (d->len - d->cur) * sizeof(uint16_t));
    d->buf[d->cur] = c;
    d->at[d->cur] = (uint16_t)((d->typing & A_CHAR) | (c == '\n' ? para_align(d, d->cur + 1) << 11 : 0));
    d->cur++; d->len++;
}

static void para_span(const wr_t *d, int a, int b, int *ps, int *pe)
{
    int s = a;
    while (s > 0 && d->buf[s - 1] != '\n') s--;
    int e = b;
    while (e < d->len && d->buf[e] != '\n') e++;
    *ps = s; *pe = e < d->len ? e + 1 : e;
}

static void target(const wr_t *d, int *a, int *b)     // selection, or the character range of the caret's paragraph
{
    if (has_sel(d)) sel_range(d, a, b); else { *a = d->cur; *b = d->cur; }
}

static void set_align(wr_t *d, int al)
{
    int a, b, ps, pe;
    target(d, &a, &b);
    para_span(d, a, b, &ps, &pe);
    for (int i = ps; i < pe; i++) if (d->buf[i] == '\n') d->at[i] = (uint16_t)((d->at[i] & ~(3 << 11)) | (al << 11));
    if (pe >= d->len && (pe == 0 || d->buf[pe - 1] != '\n')) d->tail_al = al;
    else if (b >= d->len && d->len > 0 && d->buf[d->len - 1] == '\n' && !has_sel(d)) d->tail_al = al;
}

// change one field of the format of the selection (or of the text typed next)
static void set_fmt(wr_t *d, int shift, int mask, int val)
{
    if (!has_sel(d)) { d->typing = (uint16_t)((d->typing & ~(mask << shift)) | (val << shift)); return; }
    int a, b;
    sel_range(d, &a, &b);
    for (int i = a; i < b; i++) if (d->buf[i] != '\n') d->at[i] = (uint16_t)((d->at[i] & ~(mask << shift)) | (val << shift));
}

static void toggle_flag(wr_t *d, int flag)
{
    if (!has_sel(d)) { d->typing ^= flag; return; }
    int a, b;
    sel_range(d, &a, &b);
    bool all = true;
    for (int i = a; i < b; i++) if (d->buf[i] != '\n' && !(d->at[i] & flag)) all = false;
    for (int i = a; i < b; i++) if (d->buf[i] != '\n') d->at[i] = (uint16_t)(all ? (d->at[i] & ~flag) : (d->at[i] | flag));
}

static void apply_style(wr_t *d, int si)
{
    int a, b, ps, pe;
    target(d, &a, &b);
    para_span(d, a, b, &ps, &pe);
    for (int i = ps; i < pe; i++) {
        if (d->buf[i] == '\n') d->at[i] = (uint16_t)((k_style[si].attr) | (k_style[si].al << 11));
        else d->at[i] = (uint16_t)((d->at[i] & ~A_CHAR) | k_style[si].attr);
    }
    d->typing = k_style[si].attr;
    set_align(d, k_style[si].al);
}

static void do_copy(wr_t *d)
{
    if (!has_sel(d)) return;
    int a, b;
    sel_range(d, &a, &b);
    free(cl_t); free(cl_a);
    cl_n = b - a;
    cl_t = malloc(cl_n);
    cl_a = malloc(cl_n * sizeof(uint16_t));
    if (!cl_t || !cl_a) { free(cl_t); free(cl_a); cl_t = NULL; cl_a = NULL; cl_n = 0; return; }
    memcpy(cl_t, d->buf + a, cl_n);
    memcpy(cl_a, d->at + a, cl_n * sizeof(uint16_t));
}

static void do_paste(wr_t *d)
{
    if (!cl_n) return;
    del_sel(d);
    for (int i = 0; i < cl_n && d->len < CAP - 1; i++) {
        memmove(d->buf + d->cur + 1, d->buf + d->cur, d->len - d->cur);
        memmove(d->at + d->cur + 1, d->at + d->cur, (d->len - d->cur) * sizeof(uint16_t));
        d->buf[d->cur] = cl_t[i]; d->at[d->cur] = cl_a[i];
        d->cur++; d->len++;
    }
}

// ---------------------------------------------------------------- files
static bool has_ext(const char *p, const char *e)
{
    size_t l = strlen(p), n = strlen(e);
    return l >= n && !strcasecmp(p + l - n, e);
}

static bool save_file(wr_t *d, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    if (has_ext(path, ".txt")) { fwrite(d->buf, 1, d->len, f); return fclose(f) == 0; }
    fprintf(f, "BEVELWRT 1\nT %d\n", d->tail_al);
    int i = 0;
    while (i < d->len) {
        int j = i;
        while (j < d->len && d->at[j] == d->at[i]) j++;
        fprintf(f, "R %d ", d->at[i]);
        for (int k = i; k < j; k++) {
            if (d->buf[k] == '\\') fputs("\\\\", f);
            else if (d->buf[k] == '\n') fputs("\\n", f);
            else fputc(d->buf[k], f);
        }
        fputc('\n', f);
        i = j;
    }
    return fclose(f) == 0;
}

static bool load_file(wr_t *d, const char *path)
{
    int n;
    char *t = fs_read_all(path, &n);
    if (!t) return false;
    d->len = 0; d->tail_al = 0; d->typing = A_DEF;
    if (!strncmp(t, "BEVELWRT", 8)) {
        char *ln = strchr(t, '\n');
        while (ln && *ln) {
            ln++;
            char *nx = strchr(ln, '\n');
            if (nx) *nx = 0;
            int a, off = 0;
            if (ln[0] == 'T') d->tail_al = atoi(ln + 1) & 3;
            else if (ln[0] == 'R' && sscanf(ln + 1, "%d %n", &a, &off) >= 1 && off > 0) {
                for (const char *c = ln + 1 + off; *c && d->len < CAP - 1; c++) {
                    char ch = *c;
                    if (ch == '\\' && c[1]) { c++; ch = *c == 'n' ? '\n' : *c; }
                    d->buf[d->len] = ch; d->at[d->len++] = (uint16_t)a;
                }
            }
            ln = nx;
        }
    } else {
        for (int i = 0; i < n && d->len < CAP - 1; i++) if (t[i] != '\r') { d->buf[d->len] = t[i]; d->at[d->len++] = A_DEF; }
    }
    free(t);
    d->cur = d->top = 0; d->anc = -1; d->want = -1; d->uvalid = false;
    strlcpy(d->file, path, sizeof(d->file));
    title(d);
    sync_typing(d);
    refresh(d);
    return true;
}

static void save_as(wr_t *d)
{
    char path[160];
    strlcpy(path, d->file, sizeof(path));
    if (!file_dialog(d->win, true, "Save as", path, sizeof(path))) return;
    const char *base = strrchr(path, '/') ? strrchr(path, '/') : path;
    if (!strchr(base, '.') && strlen(path) + 10 < sizeof(path)) strcat(path, ".bevelwrt");
    if (save_file(d, path)) { strlcpy(d->file, path, sizeof(d->file)); title(d); }
    else msgbox(d->win, "Bevel Write", "The file could not be saved.", MB_ERROR, MB_OK);
}

// ---------------------------------------------------------------- menus
static menu_item_t m_style[7], m_font[5], m_size[9], m_col[9], m_al[4], m_file[8], m_edit[8], m_view[2], m_fmt[10], m_help[2], m_bar[7];
static bool s_menus;

static void mi(menu_item_t *m, int i, const char *l, int cmd, menu_item_t *sub) { m[i] = (menu_item_t){l, cmd, sub, NULL, 0}; }

static void init_menus(void)
{
    if (s_menus) return;
    s_menus = true;
    for (int i = 0; i < 6; i++) mi(m_style, i, k_style[i].name, WC_STYLE + i, NULL);
    for (int i = 0; i < 4; i++) mi(m_font, i, k_fonts[i], WC_FONT + i, NULL);
    for (int i = 0; i < 8; i++) { mi(m_size, i, k_sizes[i], WC_SIZE + i, NULL); mi(m_col, i, k_colnames[i], WC_COL + i, NULL); }
    mi(m_al, 0, "&Left", WC_AL, NULL); mi(m_al, 1, "&Centered", WC_AL + 1, NULL); mi(m_al, 2, "&Right", WC_AL + 2, NULL);
    mi(m_file, 0, "&New\tCtrl+N", WC_NEW, NULL); mi(m_file, 1, "&Open...\tCtrl+O", WC_OPEN, NULL); mi(m_file, 2, "&Save\tCtrl+S", WC_SAVE, NULL);
    mi(m_file, 3, "Save &As...", WC_SAVEAS, NULL); mi(m_file, 4, "-", 0, NULL); mi(m_file, 5, "E&xit", WC_EXIT, NULL);
    mi(m_edit, 0, "&Undo\tCtrl+Z", WC_UNDO, NULL); mi(m_edit, 1, "-", 0, NULL); mi(m_edit, 2, "Cu&t\tCtrl+X", WC_CUT, NULL);
    mi(m_edit, 3, "&Copy\tCtrl+C", WC_COPY, NULL); mi(m_edit, 4, "&Paste\tCtrl+V", WC_PASTE, NULL); mi(m_edit, 5, "-", 0, NULL);
    mi(m_edit, 6, "Select A&ll\tCtrl+A", WC_ALL, NULL);
    mi(m_view, 0, "&Ruler", WC_RULER, NULL);
    mi(m_fmt, 0, "&Bold\tCtrl+B", WC_BOLD, NULL); mi(m_fmt, 1, "&Italic\tCtrl+I", WC_ITALIC, NULL); mi(m_fmt, 2, "&Underline\tCtrl+U", WC_UNDER, NULL);
    mi(m_fmt, 3, "-", 0, NULL); mi(m_fmt, 4, "&Font", 0, m_font); mi(m_fmt, 5, "&Size", 0, m_size); mi(m_fmt, 6, "&Colour", 0, m_col);
    mi(m_fmt, 7, "&Paragraph", 0, m_al); mi(m_fmt, 8, "S&tyle", 0, m_style);
    mi(m_help, 0, "&About Bevel Write", WC_ABOUT, NULL);
    mi(m_bar, 0, "&File", 0, m_file); mi(m_bar, 1, "&Edit", 0, m_edit); mi(m_bar, 2, "&View", 0, m_view);
    mi(m_bar, 3, "F&ormat", 0, m_fmt); mi(m_bar, 4, "&Help", 0, m_help);
}

// ---------------------------------------------------------------- toolbars
static const struct { const char *lbl; int cmd; } k_tb1[] = {
    {"New", WC_NEW}, {"Open", WC_OPEN}, {"Save", WC_SAVE}, {NULL, 0}, {"Cut", WC_CUT}, {"Copy", WC_COPY}, {"Paste", WC_PASTE}, {"Undo", WC_UNDO},
};
#define NTB1 ((int)(sizeof(k_tb1) / sizeof(k_tb1[0])))
static const struct { int x, w, cmd; } k_tb2[] = {
    {4, 92, WC_STYLEMENU}, {100, 84, WC_FONTMENU}, {188, 40, WC_SIZEMENU}, {236, 24, WC_BOLD}, {262, 24, WC_ITALIC}, {288, 24, WC_UNDER},
    {322, 24, WC_AL}, {348, 24, WC_AL + 1}, {374, 24, WC_AL + 2}, {408, 46, WC_COLMENU},
};
#define NTB2 ((int)(sizeof(k_tb2) / sizeof(k_tb2[0])))

static void tb1_geom(int i, int *x, int *w)
{
    int px = 4;
    for (int k = 0; k < i; k++) px += k_tb1[k].lbl ? gfx_text_w(k_tb1[k].lbl, -1, FONT_UI) + 14 : 8;
    *x = px;
    *w = k_tb1[i].lbl ? gfx_text_w(k_tb1[i].lbl, -1, FONT_UI) + 12 : 6;
}

static void combo(gfx_t *g, int x, int y, int w, const char *t)
{
    ui_draw_sunken(g, x, y, w, 20);
    gfx_fill(g, x + 2, y + 2, w - 4, 16, COL_WHITE);
    gfx_text(g, x + 5, y + 4, t, -1, FONT_UI, COL_BLACK);
    ui_draw_raised(g, x + w - 17, y + 2, 15, 16);
    for (int i = 0; i < 3; i++) gfx_hline(g, x + w - 14 + i, y + 8 + i, 7 - 2 * i, COL_BLACK);
}

static void ruler(const wr_t *d, gfx_t *g, int W, int y)
{
    int pw = imin(W - 24, 470), px = (W - pw) / 2;
    gfx_fill(g, 0, y, W, RUL_H, COL_FACE);
    gfx_fill(g, px + MX, y + 3, pw - 2 * MX, RUL_H - 6, COL_WHITE);
    gfx_frame(g, px + MX, y + 3, pw - 2 * MX, RUL_H - 6, COL_BLACK);
    for (int x = 0; x <= pw - 2 * MX; x += 12) {
        bool inch = x % 48 == 0;
        gfx_vline(g, px + MX + x, y + (inch ? 6 : 8), inch ? 6 : 2, COL_BLACK);
        if (inch && x) { char t[4]; snprintf(t, sizeof(t), "%d", x / 48); gfx_text(g, px + MX + x - 2, y + 3, t, -1, FONT_UI, COL_DESK); }
    }
    for (int i = 0; i < 4; i++) { gfx_hline(g, px + MX - 3 + i, y + 12 + i, 7 - 2 * i, COL_BLACK); gfx_hline(g, px + pw - MX - 3 + i, y + 12 + i, 7 - 2 * i, COL_BLACK); }
}

static void paint(widget_t *w, gfx_t *g)
{
    wr_t *d = w->win->user;
    int W = w->r.w, H = w->r.h, pw = imin(W - 24, 470), px = (W - pw) / 2;
    int y0 = docy0(d), ck = line_of(d, d->cur), a = 0, b = 0;
    bool sel = has_sel(d);
    if (sel) sel_range(d, &a, &b);
    uint16_t cur_a = sel ? d->at[a] : d->typing;

    gfx_fill(g, 0, 0, W, H, COL_FACE);
    // standard toolbar
    for (int i = 0; i < NTB1; i++) {
        int x, bw;
        tb1_geom(i, &x, &bw);
        if (!k_tb1[i].lbl) { gfx_vline(g, x + 2, 3, 20, COL_DESK); gfx_vline(g, x + 3, 3, 20, COL_WHITE); continue; }
        ui_draw_raised(g, x, 3, bw, 20);
        gfx_text(g, x + 6, 7, k_tb1[i].lbl, -1, FONT_UI, COL_BLACK);
    }
    gfx_hline(g, 0, TB_H, W, COL_WHITE);
    // formatting toolbar
    int sty = 0;
    for (int i = 0; i < 6; i++) if ((d->typing & A_CHAR) == k_style[i].attr) sty = i;
    int ty = TB_H + 2;
    for (int i = 0; i < NTB2; i++) {
        int x = k_tb2[i].x, bw = k_tb2[i].w, c = k_tb2[i].cmd;
        if (c == WC_STYLEMENU) combo(g, x, ty, bw, k_style[sty].name);
        else if (c == WC_FONTMENU) combo(g, x, ty, bw, k_fonts[A_FONT(cur_a)]);
        else if (c == WC_SIZEMENU) combo(g, x, ty, bw, k_sizes[A_SIZE(cur_a)]);
        else if (c == WC_COLMENU) { combo(g, x, ty, bw, ""); gfx_fill(g, x + 6, ty + 6, bw - 28, 8, k_col[A_COL(cur_a)]); }
        else {
            bool on = (c == WC_BOLD && (cur_a & A_B)) || (c == WC_ITALIC && (cur_a & A_I)) || (c == WC_UNDER && (cur_a & A_U)) ||
                      (c >= WC_AL && c < WC_AL + 3 && A_AL(d->la[ck]) == c - WC_AL);
            if (on) ui_draw_pressed(g, x, ty, bw, 20); else ui_draw_raised(g, x, ty, bw, 20);
            if (c >= WC_AL) {
                int al = c - WC_AL;
                for (int k = 0; k < 5; k++) {
                    int lw = (k & 1) ? 10 : 14, lx = al == 0 ? x + 5 : al == 1 ? x + (bw - lw) / 2 : x + bw - 5 - lw;
                    gfx_hline(g, lx, ty + 4 + k * 3, lw, COL_BLACK);
                }
            } else {
                const char *t = c == WC_BOLD ? "B" : c == WC_ITALIC ? "I" : "U";
                gfx_text(g, x + 9, ty + 4, t, -1, c == WC_BOLD ? FONT_UI_BOLD : FONT_UI, COL_BLACK);
                if (c == WC_UNDER) gfx_hline(g, x + 8, ty + 16, 7, COL_BLACK);
            }
        }
    }
    gfx_hline(g, 0, TOP - 1, W, COL_DESK);
    if (d->ruler) ruler(d, g, W, TOP);

    // page
    int ph = H - ST_H - y0;
    gfx_fill(g, 0, y0, W, ph, COL_DESK);
    gfx_fill(g, px + 3, y0 + 6, pw, ph, COL_BLACK);
    gfx_fill(g, px, y0 + 4, pw, ph, COL_WHITE);
    gfx_frame(g, px, y0 + 4, pw, ph, COL_BLACK);
    gfx_state_t st;
    gfx_save(g, &st);
    if (gfx_clip(g, px + 1, y0 + 5, pw - 2, ph - 2)) {
        for (int k = d->top; k < d->nl; k++) {
            int ly = y0 + 12 + d->ly[k] - d->ly[d->top];
            if (ly > H - ST_H) break;
            int x = px + MX + line_x0(d, k), yb = ly + d->lh[k] - 2, e = line_end(d, k);
            for (int i = d->ls[k]; i < e; i++) {
                int cw = ch_adv(d->at[i], d->buf[i]);
                bool in = sel && i >= a && i < b;
                if (in) gfx_fill(g, x, ly, cw, d->lh[k], COL_NAVY);
                draw_char(g, x, yb, d->buf[i], d->at[i], in ? COL_WHITE : k_col[A_COL(d->at[i])]);
                x += cw;
            }
            if (sel && e < d->len && d->buf[e] == '\n' && e >= a && e < b) gfx_fill(g, x, ly, 4, d->lh[k], COL_NAVY);
            if (k == ck && !sel && ui_caret_on()) gfx_vline(g, px + MX + line_x0(d, k) + xoff(d, k, d->cur), ly, d->lh[k] - 1, COL_BLACK);
        }
    }
    gfx_restore(g, &st);

    // status bar (Word 95 style panels)
    int words = 0;
    bool in = false;
    for (int i = 0; i < d->len; i++) { bool sp = d->buf[i] == ' ' || d->buf[i] == '\n'; if (!sp && !in) words++; in = !sp; }
    int pages = d->ly[d->nl] / 520 + 1, pg = d->ly[ck] / 520 + 1;
    char t[64];
    gfx_fill(g, 0, H - ST_H, W, ST_H, COL_FACE);
    ui_draw_sunken(g, 2, H - ST_H + 1, 150, ST_H - 3);
    snprintf(t, sizeof(t), "Page %d  Sec 1   %d/%d", pg, pg, pages);
    gfx_text(g, 8, H - ST_H + 4, t, -1, FONT_UI, COL_BLACK);
    ui_draw_sunken(g, 156, H - ST_H + 1, 160, ST_H - 3);
    snprintf(t, sizeof(t), "Ln %d  Col %d   Words %d", ck + 1, d->cur - d->ls[ck] + 1, words);
    gfx_text(g, 162, H - ST_H + 4, t, -1, FONT_UI, COL_BLACK);
}

// ---------------------------------------------------------------- input
static void wr_command(window_t *w, int cmd);

static void popup(widget_t *w, int x, int y, menu_item_t *items);
static void ctx_cb(void *ctx, int cmd) { window_t *w = ctx; if (wm_valid(w)) wr_command(w, cmd); }

static void popup(widget_t *w, int x, int y, menu_item_t *items)
{
    rect_t c;
    wm_client_rect(w->win, &c);
    menu_popup(items, c.x + w->r.x + x, c.y + w->r.y + y, false, ctx_cb, w->win);
}

static void move_to(wr_t *d, int off, bool shift, bool vertical)
{
    if (shift && d->anc < 0) d->anc = d->cur;
    if (!shift) d->anc = -1;
    d->cur = imax(0, imin(d->len, off));
    if (!vertical) d->want = -1;
    d->kind = 0;
    sync_typing(d);
}

static void move_line(wr_t *d, int dk, bool shift)
{
    int k = line_of(d, d->cur);
    if (d->want < 0) d->want = line_x0(d, k) + xoff(d, k, d->cur);
    int t = imax(0, imin(d->nl - 1, k + dk));
    move_to(d, off_at(d, t, d->want), shift, true);
}

static bool cv_key(widget_t *w, const event_t *e)
{
    wr_t *d = w->win->user;
    bool shift = (e->mods & MOD_SHIFT) != 0, ctrl = (e->mods & MOD_CTRL) != 0;
    int k = line_of(d, d->cur);
    if (ctrl && !(e->mods & MOD_ALT)) {
        int cmd = 0;
        switch (e->key) {
        case K_N: cmd = WC_NEW; break;  case K_O: cmd = WC_OPEN; break;  case K_S: cmd = WC_SAVE; break;
        case K_Z: cmd = WC_UNDO; break; case K_X: cmd = WC_CUT; break;   case K_C: cmd = WC_COPY; break;
        case K_V: cmd = WC_PASTE; break; case K_A: cmd = WC_ALL; break; case K_B: cmd = WC_BOLD; break;
        case K_I: cmd = WC_ITALIC; break; case K_U: cmd = WC_UNDER; break;
        default: break;
        }
        if (cmd) { wr_command(w->win, cmd); return true; }
    }
    switch (e->key) {
    case K_LEFT:  move_to(d, d->cur - 1, shift, false); break;
    case K_RIGHT: move_to(d, d->cur + 1, shift, false); break;
    case K_UP:    move_line(d, -1, shift); break;
    case K_DOWN:  move_line(d, 1, shift); break;
    case K_PGUP:  for (int i = 0; i < 10; i++) move_line(d, -1, shift); break;
    case K_PGDN:  for (int i = 0; i < 10; i++) move_line(d, 1, shift); break;
    case K_HOME:  move_to(d, ctrl ? 0 : d->ls[k], shift, false); break;
    case K_END:   move_to(d, ctrl ? d->len : line_end(d, k), shift, false); break;
    case K_ENTER: snap(d); d->kind = 0; del_sel(d); insert(d, '\n'); d->want = -1; break;
    case K_BKSP:
        if (d->kind != 2) snap(d);
        d->kind = 2;
        if (has_sel(d)) del_sel(d); else if (d->cur > 0) del_range(d, d->cur - 1, d->cur);
        sync_typing(d);
        break;
    case K_DEL:
        snap(d); d->kind = 0;
        if (has_sel(d)) del_sel(d); else if (d->cur < d->len) del_range(d, d->cur, d->cur + 1);
        break;
    default:
        if ((e->mods & (MOD_CTRL | MOD_ALT)) || (unsigned char)e->chs[0] < 32 || (unsigned char)e->chs[0] > 126) return false;
        if (d->kind != 1 || has_sel(d)) snap(d);
        d->kind = 1;
        del_sel(d);
        for (const char *c = e->chs; *c; c++) if ((unsigned char)*c >= 32 && (unsigned char)*c <= 126) insert(d, *c);
        d->want = -1;
        break;
    }
    refresh(d);
    return true;
}

static void cv_mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    wr_t *d = w->win->user;
    int W = w->r.w, pw = imin(W - 24, 470), px = (W - pw) / 2;
    if (type == EV_MOUSE_UP) { d->drag = false; if (d->anc == d->cur) d->anc = -1; ui_capture(NULL); ui_invalidate(w); return; }
    if (type == EV_MOUSE_MOVE && !d->drag) return;
    if (type == EV_MOUSE_DOWN && btn == BTN_LEFT && y < TOP) {
        if (y < TB_H) {
            for (int i = 0; i < NTB1; i++) {
                int bx, bw;
                tb1_geom(i, &bx, &bw);
                if (k_tb1[i].lbl && x >= bx && x < bx + bw) { wr_command(w->win, k_tb1[i].cmd); return; }
            }
            return;
        }
        for (int i = 0; i < NTB2; i++) {
            if (x < k_tb2[i].x || x >= k_tb2[i].x + k_tb2[i].w) continue;
            int c = k_tb2[i].cmd, bx = k_tb2[i].x, by = TB_H + 2 + 21;
            if (c == WC_STYLEMENU) popup(w, bx, by, m_style);
            else if (c == WC_FONTMENU) popup(w, bx, by, m_font);
            else if (c == WC_SIZEMENU) popup(w, bx, by, m_size);
            else if (c == WC_COLMENU) popup(w, bx, by, m_col);
            else wr_command(w->win, c);
            return;
        }
        return;
    }
    if (y < docy0(d) && type == EV_MOUSE_DOWN) return;
    int ly = y - docy0(d) - 12 + d->ly[d->top], k = d->top;
    if (ly < d->ly[d->top]) ly = d->ly[d->top];
    while (k < d->nl - 1 && d->ly[k + 1] <= ly) k++;
    int off = off_at(d, k, x - px - MX);
    if (type == EV_MOUSE_MOVE) { d->cur = off; ui_invalidate(w); return; }
    if (type != EV_MOUSE_DOWN || btn != BTN_LEFT) return;
    d->kind = 0; d->want = -1;
    if (clicks >= 2) {      // select the word
        int a = off, b = off;
        while (a > 0 && d->buf[a - 1] != ' ' && d->buf[a - 1] != '\n') a--;
        while (b < d->len && d->buf[b] != ' ' && d->buf[b] != '\n') b++;
        d->anc = a; d->cur = b;
    } else { d->cur = off; d->anc = off; d->drag = true; ui_capture(w); }
    sync_typing(d);
    ui_invalidate(w);
}

static const canvas_ops_t cv_ops = {paint, cv_key, cv_mouse};

static void wr_command(window_t *w, int cmd)
{
    wr_t *d = w->user;
    char path[160];
    d->kind = 0;
    if (cmd >= WC_STYLE && cmd < WC_STYLE + 6) { snap(d); apply_style(d, cmd - WC_STYLE); }
    else if (cmd >= WC_FONT && cmd < WC_FONT + 4) { snap(d); set_fmt(d, 3, 3, cmd - WC_FONT); }
    else if (cmd >= WC_SIZE && cmd < WC_SIZE + 8) { snap(d); set_fmt(d, 5, 7, cmd - WC_SIZE); }
    else if (cmd >= WC_COL && cmd < WC_COL + 8) { snap(d); set_fmt(d, 8, 7, cmd - WC_COL); }
    else if (cmd >= WC_AL && cmd < WC_AL + 3) { snap(d); set_align(d, cmd - WC_AL); }
    else switch (cmd) {
    case WC_NEW: snap(d); d->len = d->cur = d->top = 0; d->anc = -1; d->tail_al = 0; d->typing = A_DEF; d->file[0] = 0; title(d); break;
    case WC_OPEN:
        strlcpy(path, d->file, sizeof(path));
        if (file_dialog(w, false, "Open", path, sizeof(path)) && !load_file(d, path)) msgbox(w, "Bevel Write", "The file could not be opened.", MB_ERROR, MB_OK);
        break;
    case WC_SAVE:
        if (d->file[0]) { if (!save_file(d, d->file)) msgbox(w, "Bevel Write", "The file could not be saved.", MB_ERROR, MB_OK); }
        else save_as(d);
        break;
    case WC_SAVEAS: save_as(d); break;
    case WC_EXIT: wm_close(w); return;
    case WC_UNDO: undo(d); break;
    case WC_CUT: snap(d); do_copy(d); del_sel(d); break;
    case WC_COPY: do_copy(d); break;
    case WC_PASTE: snap(d); do_paste(d); break;
    case WC_ALL: d->anc = 0; d->cur = d->len; break;
    case WC_RULER: d->ruler = !d->ruler; break;
    case WC_BOLD: snap(d); toggle_flag(d, A_B); break;
    case WC_ITALIC: snap(d); toggle_flag(d, A_I); break;
    case WC_UNDER: snap(d); toggle_flag(d, A_U); break;
    case WC_ABOUT: msgbox(w, "About Bevel Write", "Bevel Write 2.0\nFiles: .bevelwrt (or plain .txt).\nFonts: Sans, Courier, Wide, Narrow; sizes 8-48.", MB_INFO, MB_OK); break;
    default: break;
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
    free(d->buf); free(d->ubuf); free(d->at); free(d->uat);
    free(d->ls); free(d->ly); free(d->lh); free(d->la); free(d->lw);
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
    int caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    d->buf = heap_caps_calloc(1, CAP, caps); d->ubuf = heap_caps_calloc(1, CAP, caps);
    d->at = heap_caps_calloc(CAP, 2, caps); d->uat = heap_caps_calloc(CAP, 2, caps);
    d->ls = malloc(sizeof(int) * (MAXL + 1)); d->ly = malloc(sizeof(int) * (MAXL + 1));
    d->lh = malloc(MAXL); d->la = malloc(MAXL); d->lw = malloc(2 * MAXL);
    if (!d->buf || !d->ubuf || !d->at || !d->uat || !d->ls || !d->ly || !d->lh || !d->la || !d->lw) {
        free(d->buf); free(d->ubuf); free(d->at); free(d->uat); free(d->ls); free(d->ly); free(d->lh); free(d->la); free(d->lw); free(d);
        return;
    }
    init_menus();
    d->anc = -1; d->want = -1; d->typing = A_DEF; d->ruler = true;
    window_t *w = wm_create("Bevel Write - Document1", 580, 430, WIN_RESIZABLE);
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
