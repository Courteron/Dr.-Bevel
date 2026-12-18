// Bevel Calc: a spreadsheet in the style of the mid-90s (toolbar, formula bar, grey headers, sheet tabs, status bar).
// 3 sheets of 100 rows x 26 columns. Formulas: + - * / ( ) < > = <= >= <>, A1 / $A$1 references, point-and-click references,
// SUM AVERAGE MIN MAX COUNT over ranges (A1:B3), IF ABS ROUND SQRT. Cell formats, column widths, fill handle, clipboard,
// charts (column, bar, line, pie), sorting. Native file format: .bvlcalc (text); CSV import / export.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <math.h>
#include <strings.h>
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "fsutil.h"
#include "esp_heap_caps.h"

#define NR 100
#define NC 26
#define NS 3
#define TB_H 26
#define FB_H 26
#define GY0 (TB_H + FB_H)
#define HDR_H 17
#define RH 17
#define RHW 30
#define DCW 64
#define TAB_H 22
#define ST_H 18
#define BUFN 160
#define MAXCH 6

// RGB222 colours (b<<4 | g<<2 | r)
#define COL_BLACK 0x00
#define COL_WHITE 0x3F
#define COL_FACE  0x2A
#define COL_SEL   0x3E
static const uint8_t k_fillc[8] = {0xFF, 0x0F, 0x2E, 0x3E, 0x3B, 0x0B, 0x2A, 0x17};   // none, yellow, green, blue, pink, orange, grey, red
static const uint8_t k_pal[8] = {0x20, 0x33, 0x0F, 0x3C, 0x22, 0x03, 0x28, 0x30};    // chart series colours

#define F_BOLD 1
#define F_AL(f) (((f) >> 1) & 3)     // 0 auto, 1 left, 2 centre, 3 right
#define F_FILL(f) (((f) >> 3) & 7)
#define F_NF(f) (((f) >> 6) & 3)     // 0 general, 1 0.00, 2 percent, 3 currency

typedef struct { uint8_t type, used; int r1, c1, r2, c2, x, y, w, h; char title[24]; } chart_t;

typedef struct {
    window_t *win;
    widget_t *cv;
    char *cell[NS][NR][NC];
    uint8_t fmt[NS][NR][NC];
    uint8_t colw[NS][NC];
    chart_t ch[NS][MAXCH];
    int sh, cr, cc, ar, ac, top, left;
    bool edit, grid, formulas;
    char buf[BUFN];
    int len;
    bool pt;                       // point mode: a reference was inserted by clicking / arrows
    int pt_len, pt_r, pt_c, pt_ar, pt_ac;
    int drag, drag_col, drag_x0, sel_chart, ch_dx, ch_dy;
    int fr1, fc1, fr2, fc2, ft_r, ft_c;
    char file[160];
} sheet_t;

enum { SC_NEW = 1, SC_OPEN, SC_SAVE, SC_SAVEAS, SC_EXPCSV, SC_IMPCSV, SC_EXIT, SC_CUT, SC_COPY, SC_PASTE, SC_CLEAR, SC_ALL,
       SC_FILLD, SC_FILLR, SC_INSROW, SC_INSCOL, SC_DELROW, SC_DELCOL, SC_CHART, SC_CHTYPE, SC_CHDEL, SC_BOLD, SC_SUM,
       SC_SORTA, SC_SORTD, SC_STATS, SC_GRID, SC_FORM, SC_ABOUT, SC_ALIGN = 100, SC_NUMF = 110, SC_FILL = 120 };

static window_t *s_win;

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }

// ---------------------------------------------------------------- formula evaluator
static sheet_t *E;
static const char *p;
static int s_depth, s_err;   // 1 syntax, 2 name, 3 div/0, 4 reference / circular

static double p_cmp(void);
static double p_expr(void);
static void skip(void) { while (*p == ' ') p++; }

static bool ref(const char **q, int *r, int *c)
{
    const char *t = *q;
    if (*t == '$') t++;
    if (!isalpha((unsigned char)*t)) return false;
    int col = toupper((unsigned char)*t) - 'A';
    t++;
    if (*t == '$') t++;
    if (!isdigit((unsigned char)*t)) return false;
    int row = 0;
    while (isdigit((unsigned char)*t)) { if (row < 9999) row = row * 10 + (*t - '0'); t++; }
    row--;
    if (col < 0 || col >= NC || row < 0 || row >= NR) { s_err = 4; return false; }
    *r = row; *c = col; *q = t;
    return true;
}

static bool is_number(const char *t, double *v)
{
    char *e;
    while (*t == ' ') t++;
    if (!*t) return false;
    *v = strtod(t, &e);
    while (*e == ' ') e++;
    return e != t && *e == 0;
}

// numeric value of a cell; false for an empty or text cell
static bool cell_num(int r, int c, double *v)
{
    const char *t = E->cell[E->sh][r][c];
    *v = 0;
    if (!t || !*t) return false;
    if (t[0] == '=') {
        if (s_depth > 24) { s_err = 4; return true; }
        const char *save = p;
        s_depth++;
        p = t + 1;
        *v = p_cmp();
        skip();
        if (*p && !s_err) s_err = 1;
        s_depth--;
        p = save;
        return true;
    }
    return is_number(t, v);
}

static double num_at(sheet_t *s, int r, int c)
{
    double v;
    E = s; s_err = 0; s_depth = 0;
    cell_num(r, c, &v);
    return s_err ? 0 : v;
}

static bool cell_num_at(sheet_t *s, int r, int c, double *v)
{
    E = s; s_err = 0; s_depth = 0;
    return cell_num(r, c, v);
}

static double p_factor(void)
{
    skip();
    if (*p == '-') { p++; return -p_factor(); }
    if (*p == '+') { p++; return p_factor(); }
    if (*p == '(') {
        p++;
        double v = p_cmp();
        skip();
        if (*p == ')') p++; else s_err = 1;
        return v;
    }
    if (isdigit((unsigned char)*p) || *p == '.') {
        char *e;
        double v = strtod(p, &e);
        p = e;
        return v;
    }
    if (isalpha((unsigned char)*p) || *p == '$') {
        const char *q = p;
        int r = 0, c = 0;
        if (ref(&q, &r, &c)) {
            p = q;
            double v;
            cell_num(r, c, &v);
            return v;
        }
        if (s_err) return 0;
        char name[10];
        int n = 0;
        while (isalpha((unsigned char)*p) && n < 9) name[n++] = (char)toupper((unsigned char)*p++);
        name[n] = 0;
        skip();
        if (*p != '(') { s_err = 2; return 0; }
        p++;
        double sum = 0, mn = 1e300, mx = -1e300, a[3] = {0, 0, 0};
        int cnt = 0, na = 0;
        for (;;) {
            skip();
            const char *q2 = p;
            int r1 = 0, c1 = 0, r2 = 0, c2 = 0;
            double v = 0;
            if (ref(&q2, &r1, &c1) && *q2 == ':') {
                const char *q3 = q2 + 1;
                if (!ref(&q3, &r2, &c2)) { s_err = 1; return 0; }
                p = q3;
                for (int rr = imin(r1, r2); rr <= imax(r1, r2); rr++)
                    for (int cc = imin(c1, c2); cc <= imax(c1, c2); cc++)
                        if (cell_num(rr, cc, &v)) { sum += v; cnt++; if (v < mn) mn = v; if (v > mx) mx = v; }
            } else {
                v = p_cmp();
                sum += v; cnt++; if (v < mn) mn = v; if (v > mx) mx = v;
                if (na < 3) a[na] = v;
                na++;
            }
            skip();
            if (*p == ',' || *p == ';') { p++; continue; }
            break;
        }
        if (*p == ')') p++; else s_err = 1;
        if (!strcmp(name, "SUM")) return sum;
        if (!strcmp(name, "COUNT")) return cnt;
        if (!strcmp(name, "AVERAGE") || !strcmp(name, "AVG")) return cnt ? sum / cnt : 0;
        if (!strcmp(name, "MIN")) return cnt ? mn : 0;
        if (!strcmp(name, "MAX")) return cnt ? mx : 0;
        if (!strcmp(name, "IF")) return a[0] != 0 ? (na > 1 ? a[1] : 0) : (na > 2 ? a[2] : 0);
        if (!strcmp(name, "ABS")) return fabs(a[0]);
        if (!strcmp(name, "SQRT")) { if (a[0] < 0) { s_err = 1; return 0; } return sqrt(a[0]); }
        if (!strcmp(name, "ROUND")) { double f = pow(10, na > 1 ? (int)a[1] : 0); return round(a[0] * f) / f; }
        s_err = 2;
        return 0;
    }
    s_err = 1;
    return 0;
}

static double p_term(void)
{
    double v = p_factor();
    for (;;) {
        skip();
        if (*p == '*') { p++; v *= p_factor(); }
        else if (*p == '/') {
            p++;
            double d = p_factor();
            if (d == 0) { s_err = 3; return 0; }
            v /= d;
        } else return v;
    }
}

static double p_expr(void)
{
    double v = p_term();
    for (;;) {
        skip();
        if (*p == '+') { p++; v += p_term(); }
        else if (*p == '-') { p++; v -= p_term(); }
        else return v;
    }
}

static double p_cmp(void)
{
    double v = p_expr();
    skip();
    int op;
    if (*p == '<') { p++; if (*p == '=') { p++; op = 4; } else if (*p == '>') { p++; op = 6; } else op = 1; }
    else if (*p == '>') { p++; if (*p == '=') { p++; op = 5; } else op = 2; }
    else if (*p == '=') { p++; op = 3; }
    else return v;
    double w = p_expr();
    switch (op) {
    case 1: return v < w;
    case 2: return v > w;
    case 3: return v == w;
    case 4: return v <= w;
    case 5: return v >= w;
    default: return v != w;
    }
}

static void fmt_num(double v, int nf, char *o, int n)
{
    switch (nf) {
    case 1: snprintf(o, n, "%.2f", v); break;
    case 2: snprintf(o, n, "%.0f%%", v * 100); break;
    case 3: snprintf(o, n, "$%.2f", v); break;
    default: snprintf(o, n, "%.10g", v);
    }
}

// text shown in a cell; *al = 0 left, 1 centre, 2 right
static void cell_text(sheet_t *s, int r, int c, char *out, int n, int *al)
{
    const char *t = s->cell[s->sh][r][c];
    int f = s->fmt[s->sh][r][c], nf = F_NF(f), a = F_AL(f);
    bool num = false;
    out[0] = 0;
    if (t) {
        double v;
        E = s;
        if (t[0] == '=' && !s->formulas) {
            s_err = 0; s_depth = 0;
            cell_num(r, c, &v);
            num = true;
            if (s_err) strlcpy(out, s_err == 3 ? "#DIV/0!" : s_err == 2 ? "#NAME?" : s_err == 4 ? "#REF!" : "#VALUE!", n);
            else fmt_num(v, nf, out, n);
        } else if (t[0] != '=' && is_number(t, &v)) {
            num = true;
            if (nf) fmt_num(v, nf, out, n); else strlcpy(out, t, n);
        } else strlcpy(out, t, n);
    }
    *al = a == 0 ? (num ? 2 : 0) : a == 1 ? 0 : a == 2 ? 1 : 2;
}

// ---------------------------------------------------------------- data
static void set_cell(sheet_t *s, int r, int c, const char *t)
{
    free(s->cell[s->sh][r][c]);
    s->cell[s->sh][r][c] = (t && *t) ? strdup(t) : NULL;
}

static void clear_all(sheet_t *s)
{
    for (int a = 0; a < NS; a++) for (int r = 0; r < NR; r++) for (int c = 0; c < NC; c++) { free(s->cell[a][r][c]); s->cell[a][r][c] = NULL; }
    memset(s->fmt, 0, sizeof(s->fmt));
    memset(s->colw, 0, sizeof(s->colw));
    memset(s->ch, 0, sizeof(s->ch));
    s->cr = s->cc = s->ar = s->ac = s->top = s->left = 0;
    s->edit = false; s->pt = false; s->sel_chart = -1; s->sh = 0;
}

static void title(sheet_t *s)
{
    char t[200];
    const char *f = s->file[0] ? strrchr(s->file, '/') : NULL;
    snprintf(t, sizeof(t), "Bevel Calc - %s", f ? f + 1 : s->file[0] ? s->file : "Book1");
    wm_set_title(s->win, t);
}

static void refstr(int r, int c, char *o) { snprintf(o, 12, "%c%d", 'A' + c, r + 1); }

static void sel(const sheet_t *s, int *r1, int *c1, int *r2, int *c2)
{
    *r1 = imin(s->ar, s->cr); *r2 = imax(s->ar, s->cr);
    *c1 = imin(s->ac, s->cc); *c2 = imax(s->ac, s->cc);
}

// copy a formula moving its relative references by (dr, dc); $ keeps a column or a row fixed
static void shift_formula(const char *s, int dr, int dc, char *o, int n)
{
    int k = 0;
    while (*s && k < n - 12) {
        if (isalpha((unsigned char)*s) || *s == '$') {
            const char *t = s;
            bool fc = false, fr = false;
            if (*t == '$') { fc = true; t++; }
            if (isalpha((unsigned char)*t) && !isalpha((unsigned char)t[1])) {
                int col = toupper((unsigned char)*t) - 'A';
                const char *u = t + 1;
                if (*u == '$') { fr = true; u++; }
                if (isdigit((unsigned char)*u)) {
                    int row = 0;
                    while (isdigit((unsigned char)*u)) { if (row < 9999) row = row * 10 + (*u - '0'); u++; }
                    if (!isalnum((unsigned char)*u)) {
                        if (!fc) col += dc;
                        if (!fr) row += dr;
                        if (col < 0 || col >= NC || row < 1 || row > NR) k += snprintf(o + k, n - k, "#REF!");
                        else k += snprintf(o + k, n - k, "%s%c%s%d", fc ? "$" : "", 'A' + col, fr ? "$" : "", row);
                        s = u;
                        continue;
                    }
                }
            }
            const char *st = s;
            while (isalnum((unsigned char)*s)) o[k++] = *s++;
            if (s == st) o[k++] = *s++;
            continue;
        }
        o[k++] = *s++;
    }
    o[k] = 0;
}

static void copy_cell(sheet_t *s, int sr, int sc, int dr, int dc)
{
    const char *t = s->cell[s->sh][sr][sc];
    if (t && t[0] == '=') {
        char b[BUFN * 2];
        shift_formula(t + 1, dr - sr, dc - sc, b + 1, sizeof(b) - 1);
        b[0] = '=';
        set_cell(s, dr, dc, b);
    } else set_cell(s, dr, dc, t);
    s->fmt[s->sh][dr][dc] = s->fmt[s->sh][sr][sc];
}

// ---------------------------------------------------------------- geometry
static int cw(const sheet_t *s, int c) { int w = s->colw[s->sh][c]; return w ? w : DCW; }
static int vx(const sheet_t *s, int c) { int x = 0; for (int i = 0; i < c; i++) x += cw(s, i); return x; }
static int sx_of(const sheet_t *s, int c) { return RHW + vx(s, c) - vx(s, s->left); }
static int sy_of(const sheet_t *s, int r) { return GY0 + HDR_H + (r - s->top) * RH; }
static int vis_rows(const sheet_t *s) { int v = (s->cv->r.h - GY0 - HDR_H - TAB_H - ST_H) / RH; return v < 1 ? 1 : v; }

static int col_at(const sheet_t *s, int x)
{
    for (int c = s->left; c < NC; c++) { int x0 = sx_of(s, c); if (x >= x0 && x < x0 + cw(s, c)) return c; }
    return -1;
}

static void cell_at(const sheet_t *s, int x, int y, int *r, int *c)    // clamped to the visible grid
{
    int rr = s->top + (y - GY0 - HDR_H) / RH;
    if (y < GY0 + HDR_H) rr = s->top - 1;
    *r = imax(0, imin(NR - 1, rr));
    int cc = col_at(s, x);
    if (cc < 0) cc = x < RHW ? s->left - 1 : NC - 1;
    if (x >= sx_of(s, s->left) && cc < 0) cc = NC - 1;
    *c = imax(0, imin(NC - 1, cc));
}

static void goto_cell(sheet_t *s, int r, int c, bool extend)
{
    r = imax(0, imin(NR - 1, r));
    c = imax(0, imin(NC - 1, c));
    s->cr = r; s->cc = c;
    if (!extend) { s->ar = r; s->ac = c; }
    if (r < s->top) s->top = r;
    if (r >= s->top + vis_rows(s)) s->top = r - vis_rows(s) + 1;
    if (c < s->left) s->left = c;
    while (s->left < c && sx_of(s, c) + cw(s, c) > s->cv->r.w) s->left++;
    ui_invalidate(s->cv);
}

// ---------------------------------------------------------------- editing
static void commit(sheet_t *s)
{
    if (!s->edit) return;
    s->buf[s->len] = 0;
    set_cell(s, s->cr, s->cc, s->buf);
    s->edit = false; s->pt = false;
}

static void begin_edit(sheet_t *s, bool keep)
{
    const char *t = s->cell[s->sh][s->cr][s->cc];
    s->buf[0] = 0;
    if (keep && t) strlcpy(s->buf, t, BUFN);
    s->len = (int)strlen(s->buf);
    s->edit = true; s->pt = false;
}

static bool pointing(const sheet_t *s)
{
    return s->edit && s->buf[0] == '=' && (s->pt || (s->len > 0 && strchr("=+-*/(,;:<>^&", s->buf[s->len - 1])));
}

// put "ref" (or "ref:ref") in the formula, replacing the one inserted by the previous click / arrow
static void point_set(sheet_t *s, int r1, int c1, int r2, int c2)
{
    char a[12], b[12], t[28];
    s->len -= s->pt ? s->pt_len : 0;
    s->buf[s->len] = 0;
    refstr(r1, c1, a);
    if (r1 == r2 && c1 == c2) strlcpy(t, a, sizeof(t));
    else { refstr(r2, c2, b); snprintf(t, sizeof(t), "%s:%s", a, b); }
    if (s->len + (int)strlen(t) < BUFN - 1) { strcpy(s->buf + s->len, t); s->len += (int)strlen(t); s->pt_len = (int)strlen(t); }
    s->pt = true;
}

// ---------------------------------------------------------------- clipboard
static struct { int h, w, sr, sc; bool cut; char **t; uint8_t *f; } clip;

static void clip_free(void)
{
    if (clip.t) { for (int i = 0; i < clip.h * clip.w; i++) free(clip.t[i]); free(clip.t); free(clip.f); }
    memset(&clip, 0, sizeof(clip));
}

static void do_copy(sheet_t *s, bool cut)
{
    int r1, c1, r2, c2;
    sel(s, &r1, &c1, &r2, &c2);
    clip_free();
    clip.h = r2 - r1 + 1; clip.w = c2 - c1 + 1; clip.sr = r1; clip.sc = c1; clip.cut = cut;
    clip.t = calloc(clip.h * clip.w, sizeof(char *));
    clip.f = calloc(clip.h * clip.w, 1);
    if (!clip.t || !clip.f) { clip_free(); return; }
    for (int i = 0; i < clip.h; i++) for (int j = 0; j < clip.w; j++) {
        const char *t = s->cell[s->sh][r1 + i][c1 + j];
        clip.t[i * clip.w + j] = t ? strdup(t) : NULL;
        clip.f[i * clip.w + j] = s->fmt[s->sh][r1 + i][c1 + j];
        if (cut) { set_cell(s, r1 + i, c1 + j, NULL); s->fmt[s->sh][r1 + i][c1 + j] = 0; }
    }
}

static void do_paste(sheet_t *s)
{
    if (!clip.t) return;
    for (int i = 0; i < clip.h; i++) for (int j = 0; j < clip.w; j++) {
        int r = s->cr + i, c = s->cc + j;
        if (r >= NR || c >= NC) continue;
        const char *t = clip.t[i * clip.w + j];
        if (t && t[0] == '=' && !clip.cut) {
            char b[BUFN * 2];
            shift_formula(t + 1, r - (clip.sr + i), c - (clip.sc + j), b + 1, sizeof(b) - 1);
            b[0] = '=';
            set_cell(s, r, c, b);
        } else set_cell(s, r, c, t);
        s->fmt[s->sh][r][c] = clip.f[i * clip.w + j];
    }
    s->ar = s->cr; s->ac = s->cc;
    s->cr = imin(NR - 1, s->cr + clip.h - 1); s->cc = imin(NC - 1, s->cc + clip.w - 1);
    if (clip.cut) clip_free();
}

static bool literal_num(sheet_t *s, int r, int c, double *v)
{
    const char *t = s->cell[s->sh][r][c];
    return t && t[0] != '=' && is_number(t, v);
}

// fill handle: copy the source block down or right (a 2+ cell numeric column / row continues its series)
static void do_fill(sheet_t *s, int r1, int c1, int r2, int c2, int tr, int tc)
{
    int h = r2 - r1 + 1, w = c2 - c1 + 1;
    int dv = tr > r2 ? tr - r2 : 0, dh = tc > c2 ? tc - c2 : 0;
    if (dv > 0 && dv >= dh) {
        for (int c = c1; c <= c2; c++) {
            double v0 = 0, v1 = 0;
            bool ser = h >= 2 && literal_num(s, r2 - 1, c, &v0) && literal_num(s, r2, c, &v1);
            for (int t = r2 + 1; t <= tr && t < NR; t++) {
                if (ser) { char b[32]; snprintf(b, sizeof(b), "%.10g", v1 + (v1 - v0) * (t - r2)); set_cell(s, t, c, b); s->fmt[s->sh][t][c] = s->fmt[s->sh][r2][c]; }
                else copy_cell(s, r1 + (t - r1) % h, c, t, c);
            }
        }
        s->ar = r1; s->ac = c1; s->cr = imin(NR - 1, tr); s->cc = c2;
    } else if (dh > 0) {
        for (int r = r1; r <= r2; r++) {
            double v0 = 0, v1 = 0;
            bool ser = w >= 2 && literal_num(s, r, c2 - 1, &v0) && literal_num(s, r, c2, &v1);
            for (int t = c2 + 1; t <= tc && t < NC; t++) {
                if (ser) { char b[32]; snprintf(b, sizeof(b), "%.10g", v1 + (v1 - v0) * (t - c2)); set_cell(s, r, t, b); s->fmt[s->sh][r][t] = s->fmt[s->sh][r][c2]; }
                else copy_cell(s, r, c1 + (t - c1) % w, r, t);
            }
        }
        s->ar = r1; s->ac = c1; s->cr = r2; s->cc = imin(NC - 1, tc);
    }
}

// Ctrl+D / Ctrl+R: copy the first row / column of the selection over the rest
static void fill_sel(sheet_t *s, bool down)
{
    int r1, c1, r2, c2;
    sel(s, &r1, &c1, &r2, &c2);
    for (int r = r1; r <= r2; r++) for (int c = c1; c <= c2; c++) {
        if (down && r > r1) copy_cell(s, r1, c, r, c);
        if (!down && c > c1) copy_cell(s, r, c1, r, c);
    }
}

static void apply_fmt(sheet_t *s, int cmd)
{
    int r1, c1, r2, c2;
    sel(s, &r1, &c1, &r2, &c2);
    bool on = !(s->fmt[s->sh][s->cr][s->cc] & F_BOLD);
    for (int r = r1; r <= r2; r++) for (int c = c1; c <= c2; c++) {
        uint8_t *f = &s->fmt[s->sh][r][c];
        if (cmd == SC_BOLD) *f = (uint8_t)(on ? (*f | F_BOLD) : (*f & ~F_BOLD));
        else if (cmd >= SC_ALIGN && cmd < SC_ALIGN + 4) *f = (uint8_t)((*f & ~(3 << 1)) | ((cmd - SC_ALIGN) << 1));
        else if (cmd >= SC_NUMF && cmd < SC_NUMF + 4) *f = (uint8_t)((*f & ~(3 << 6)) | ((cmd - SC_NUMF) << 6));
        else if (cmd >= SC_FILL && cmd < SC_FILL + 8) *f = (uint8_t)((*f & ~(7 << 3)) | ((cmd - SC_FILL) << 3));
    }
}

static void autosum(sheet_t *s)
{
    int r1, c1, r2, c2;
    sel(s, &r1, &c1, &r2, &c2);
    char b[40], a[12], z[12];
    if (r1 == r2 && c1 == c2) {
        int r = r1 - 1;
        double v;
        while (r >= 0 && cell_num_at(s, r, c1, &v)) r--;
        if (r == r1 - 1) return;
        refstr(r + 1, c1, a); refstr(r1 - 1, c1, z);
        snprintf(b, sizeof(b), "=SUM(%s:%s)", a, z);
        set_cell(s, r1, c1, b);
    } else {
        if (r2 + 1 >= NR) return;
        for (int c = c1; c <= c2; c++) {
            refstr(r1, c, a); refstr(r2, c, z);
            snprintf(b, sizeof(b), "=SUM(%s:%s)", a, z);
            set_cell(s, r2 + 1, c, b);
        }
    }
}

// ---------------------------------------------------------------- sort, insert / delete, statistics
static sheet_t *S_sort;
static int sort_col, sort_desc;

static int sort_cmp(const void *a, const void *b)
{
    int ra = *(const int *)a, rb = *(const int *)b;
    const char *ta = S_sort->cell[S_sort->sh][ra][sort_col], *tb = S_sort->cell[S_sort->sh][rb][sort_col];
    double va = 0, vb = 0;
    int res;
    if (!ta || !*ta) res = (!tb || !*tb) ? 0 : 1;       // empty cells go last
    else if (!tb || !*tb) res = -1;
    else {
        bool na = ta[0] == '=' ? true : is_number(ta, &va), nb = tb[0] == '=' ? true : is_number(tb, &vb);
        if (ta[0] == '=') va = num_at(S_sort, ra, sort_col);
        if (tb[0] == '=') vb = num_at(S_sort, rb, sort_col);
        if (na && nb) res = va < vb ? -1 : va > vb;
        else res = strcasecmp(ta, tb);
        if (sort_desc) res = -res;
    }
    return res ? res : ra - rb;
}

static void do_sort(sheet_t *s, bool desc)
{
    int r1, c1, r2, c2;
    sel(s, &r1, &c1, &r2, &c2);
    if (r1 == r2) return;
    int n = r2 - r1 + 1, idx[NR];
    for (int i = 0; i < n; i++) idx[i] = r1 + i;
    S_sort = s; sort_col = c1; sort_desc = desc;
    qsort(idx, n, sizeof(int), sort_cmp);
    char **tmp = malloc(sizeof(char *) * NC * n);
    uint8_t *tf = malloc(NC * n);
    if (!tmp || !tf) { free(tmp); free(tf); return; }
    for (int i = 0; i < n; i++) for (int c = c1; c <= c2; c++) { tmp[i * NC + c] = s->cell[s->sh][idx[i]][c]; tf[i * NC + c] = s->fmt[s->sh][idx[i]][c]; }
    for (int i = 0; i < n; i++) for (int c = c1; c <= c2; c++) { s->cell[s->sh][r1 + i][c] = tmp[i * NC + c]; s->fmt[s->sh][r1 + i][c] = tf[i * NC + c]; }
    free(tmp); free(tf);
}

static void row_op(sheet_t *s, int at, bool insert)
{
    int sh = s->sh;
    if (insert) {
        for (int c = 0; c < NC; c++) free(s->cell[sh][NR - 1][c]);
        memmove(&s->cell[sh][at + 1], &s->cell[sh][at], sizeof(char *) * NC * (NR - 1 - at));
        memmove(&s->fmt[sh][at + 1], &s->fmt[sh][at], NC * (NR - 1 - at));
        memset(&s->cell[sh][at], 0, sizeof(char *) * NC);
        memset(&s->fmt[sh][at], 0, NC);
    } else {
        for (int c = 0; c < NC; c++) free(s->cell[sh][at][c]);
        memmove(&s->cell[sh][at], &s->cell[sh][at + 1], sizeof(char *) * NC * (NR - 1 - at));
        memmove(&s->fmt[sh][at], &s->fmt[sh][at + 1], NC * (NR - 1 - at));
        memset(&s->cell[sh][NR - 1], 0, sizeof(char *) * NC);
        memset(&s->fmt[sh][NR - 1], 0, NC);
    }
}

static void col_op(sheet_t *s, int at, bool insert)
{
    int sh = s->sh;
    for (int r = 0; r < NR; r++) {
        if (insert) {
            free(s->cell[sh][r][NC - 1]);
            memmove(&s->cell[sh][r][at + 1], &s->cell[sh][r][at], sizeof(char *) * (NC - 1 - at));
            memmove(&s->fmt[sh][r][at + 1], &s->fmt[sh][r][at], NC - 1 - at);
            s->cell[sh][r][at] = NULL; s->fmt[sh][r][at] = 0;
        } else {
            free(s->cell[sh][r][at]);
            memmove(&s->cell[sh][r][at], &s->cell[sh][r][at + 1], sizeof(char *) * (NC - 1 - at));
            memmove(&s->fmt[sh][r][at], &s->fmt[sh][r][at + 1], NC - 1 - at);
            s->cell[sh][r][NC - 1] = NULL; s->fmt[sh][r][NC - 1] = 0;
        }
    }
}

static void sel_stats(sheet_t *s, double *sum, int *cnt, double *mn, double *mx)
{
    int r1, c1, r2, c2;
    sel(s, &r1, &c1, &r2, &c2);
    *sum = 0; *cnt = 0; *mn = 0; *mx = 0;
    for (int r = r1; r <= r2; r++) for (int c = c1; c <= c2; c++) {
        double v;
        if (cell_num_at(s, r, c, &v) && !s_err) {
            if (!*cnt || v < *mn) *mn = v;
            if (!*cnt || v > *mx) *mx = v;
            *sum += v; (*cnt)++;
        }
    }
}

// ---------------------------------------------------------------- files
static bool save_csv(sheet_t *s, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    int lr = -1, lc = -1;
    for (int r = 0; r < NR; r++) for (int c = 0; c < NC; c++) if (s->cell[s->sh][r][c]) { if (r > lr) lr = r; if (c > lc) lc = c; }
    for (int r = 0; r <= lr; r++) {
        for (int c = 0; c <= lc; c++) {
            const char *t = s->cell[s->sh][r][c];
            if (c) fputc(',', f);
            if (!t) continue;
            if (strpbrk(t, ",\"\n")) {
                fputc('"', f);
                for (; *t; t++) { if (*t == '"') fputc('"', f); fputc(*t, f); }
                fputc('"', f);
            } else fputs(t, f);
        }
        fputc('\n', f);
    }
    return fclose(f) == 0;
}

static bool load_csv(sheet_t *s, const char *path)
{
    int n;
    char *d = fs_read_all(path, &n);
    if (!d) return false;
    clear_all(s);
    char fld[BUFN];
    int r = 0, c = 0, l = 0;
    bool q = false;
    for (int i = 0; i <= n; i++) {
        char ch = i < n ? d[i] : '\n';
        if (q) {
            if (ch == '"') { if (i + 1 < n && d[i + 1] == '"') { if (l < BUFN - 1) fld[l++] = '"'; i++; } else q = false; }
            else if (l < BUFN - 1) fld[l++] = ch;
            continue;
        }
        if (ch == '"') { q = true; continue; }
        if (ch == ',' || ch == '\n' || ch == '\r') {
            if (ch == '\r' && i + 1 < n && d[i + 1] == '\n') continue;
            fld[l] = 0;
            if (r < NR && c < NC) set_cell(s, r, c, fld);
            l = 0;
            if (ch == ',') c++; else { r++; c = 0; }
            continue;
        }
        if (l < BUFN - 1) fld[l++] = ch;
    }
    free(d);
    return true;
}

// .bvlcalc: "BVLCALC 2", then lines  W sheet col width | C sheet row col fmt text | G sheet type r1 c1 r2 c2 x y w h title
static bool save_bvl(sheet_t *s, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fputs("BVLCALC 2\n", f);
    for (int a = 0; a < NS; a++) {
        for (int c = 0; c < NC; c++) if (s->colw[a][c]) fprintf(f, "W %d %d %d\n", a, c, s->colw[a][c]);
        for (int r = 0; r < NR; r++) for (int c = 0; c < NC; c++) {
            const char *t = s->cell[a][r][c];
            if (!t && !s->fmt[a][r][c]) continue;
            fprintf(f, "C %d %d %d %d ", a, r, c, s->fmt[a][r][c]);
            for (; t && *t; t++) { if (*t == '\\') fputs("\\\\", f); else if (*t == '\n') fputs("\\n", f); else if (*t != '\r') fputc(*t, f); }
            fputc('\n', f);
        }
        for (int i = 0; i < MAXCH; i++) {
            const chart_t *h = &s->ch[a][i];
            if (h->used) fprintf(f, "G %d %d %d %d %d %d %d %d %d %d %s\n", a, h->type, h->r1, h->c1, h->r2, h->c2, h->x, h->y, h->w, h->h, h->title);
        }
    }
    return fclose(f) == 0;
}

static bool load_bvl(sheet_t *s, const char *path)
{
    int n;
    char *d = fs_read_all(path, &n);
    if (!d) return false;
    if (strncmp(d, "BVLCALC", 7)) { free(d); return false; }
    clear_all(s);
    char *ln = strchr(d, '\n');
    while (ln && *ln) {
        ln++;
        char *nx = strchr(ln, '\n');
        if (nx) *nx = 0;
        int a, b, c, e, off = 0;
        if (ln[0] == 'W' && sscanf(ln + 1, "%d %d %d", &a, &b, &c) == 3 && a >= 0 && a < NS && b >= 0 && b < NC) s->colw[a][b] = (uint8_t)c;
        else if (ln[0] == 'C' && sscanf(ln + 1, "%d %d %d %d %n", &a, &b, &c, &e, &off) >= 4 && off > 0 && a >= 0 && a < NS && b >= 0 && b < NR && c >= 0 && c < NC) {
            char *t = ln + 1 + off, *o = t;
            for (char *i = t; *i; i++) { if (*i == '\\' && i[1]) { i++; *o++ = *i == 'n' ? '\n' : *i; } else *o++ = *i; }
            *o = 0;
            int sv = s->sh; s->sh = a; set_cell(s, b, c, t); s->sh = sv;
            s->fmt[a][b][c] = (uint8_t)e;
        } else if (ln[0] == 'G') {
            int ty, r1, c1, r2, c2, x, y, w, h;
            if (sscanf(ln + 1, "%d %d %d %d %d %d %d %d %d %d %n", &a, &ty, &r1, &c1, &r2, &c2, &x, &y, &w, &h, &off) >= 10 && off > 0 && a >= 0 && a < NS) {
                for (int i = 0; i < MAXCH; i++) if (!s->ch[a][i].used) {
                    chart_t *k = &s->ch[a][i];
                    k->used = 1; k->type = (uint8_t)ty; k->r1 = r1; k->c1 = c1; k->r2 = r2; k->c2 = c2; k->x = x; k->y = y; k->w = w; k->h = h;
                    strlcpy(k->title, ln + 1 + off, sizeof(k->title));
                    break;
                }
            }
        }
        ln = nx;
    }
    free(d);
    return true;
}

static bool has_ext(const char *path, const char *ext)
{
    size_t l = strlen(path), e = strlen(ext);
    return l >= e && !strcasecmp(path + l - e, ext);
}

// ---------------------------------------------------------------- charts
typedef struct { int ns, nc; double v[8][16]; char lab[16][12]; char ser[8][12]; } cdata_t;
static cdata_t cd;

static bool text_cell(sheet_t *s, int r, int c)
{
    const char *t = s->cell[s->sh][r][c];
    double v;
    return t && *t && t[0] != '=' && !is_number(t, &v);
}

static void chart_data(sheet_t *s, const chart_t *ch)
{
    int labc = (ch->c2 > ch->c1 && text_cell(s, ch->r2, ch->c1)) ? 1 : 0;
    int hdr = (ch->r2 > ch->r1 && text_cell(s, ch->r1, ch->c1 + labc)) ? 1 : 0;
    cd.ns = imin(8, ch->c2 - ch->c1 + 1 - labc);
    cd.nc = imin(16, ch->r2 - ch->r1 + 1 - hdr);
    if (cd.ns < 1) cd.ns = 1;
    if (cd.nc < 1) cd.nc = 1;
    for (int i = 0; i < cd.nc; i++) {
        const char *t = labc ? s->cell[s->sh][ch->r1 + hdr + i][ch->c1] : NULL;
        if (t) strlcpy(cd.lab[i], t, sizeof(cd.lab[i])); else snprintf(cd.lab[i], sizeof(cd.lab[i]), "%d", i + 1);
        for (int k = 0; k < cd.ns; k++) cd.v[k][i] = num_at(s, ch->r1 + hdr + i, ch->c1 + labc + k);
    }
    for (int k = 0; k < cd.ns; k++) {
        const char *t = hdr ? s->cell[s->sh][ch->r1][ch->c1 + labc + k] : NULL;
        if (t) strlcpy(cd.ser[k], t, sizeof(cd.ser[k])); else snprintf(cd.ser[k], sizeof(cd.ser[k]), "Series%d", k + 1);
    }
}

static void clipped_text(gfx_t *g, int x, int y, int maxw, const char *t, int font)
{
    char b[16];
    strlcpy(b, t, sizeof(b));
    int n = (int)strlen(b);
    while (n > 0 && gfx_text_w(b, n, font) > maxw) n--;
    if (n > 0) gfx_text(g, x, y, b, n, font, COL_BLACK);
}

static void draw_chart(sheet_t *s, gfx_t *g, const chart_t *ch, int x, int y, bool selected)
{
    int W = ch->w, H = ch->h;
    gfx_fill(g, x, y, W, H, COL_WHITE);
    gfx_frame(g, x, y, W, H, COL_BLACK);
    gfx_text(g, x + (W - gfx_text_w(ch->title, -1, FONT_UI_BOLD)) / 2, y + 4, ch->title, -1, FONT_UI_BOLD, COL_BLACK);
    chart_data(s, ch);
    bool pie = ch->type == 3, legend = pie || cd.ns > 1;
    int left = x + (ch->type == 1 ? 52 : 40), top = y + 22, right = x + W - (legend ? 76 : 10), bottom = y + H - (ch->type == 1 ? 8 : 20);
    if (right - left < 20 || bottom - top < 20) return;
    if (legend) {
        int n = pie ? cd.nc : cd.ns;
        for (int k = 0; k < n && k < 8; k++) {
            gfx_fill(g, x + W - 70, top + k * 15, 9, 9, k_pal[k]);
            gfx_frame(g, x + W - 70, top + k * 15, 9, 9, COL_BLACK);
            clipped_text(g, x + W - 58, top + k * 15 - 2, 54, pie ? cd.lab[k] : cd.ser[k], FONT_UI);
        }
    }
    if (pie) {
        double tot = 0, acc = 0, ang[17];
        for (int i = 0; i < cd.nc; i++) tot += fabs(cd.v[0][i]);
        if (tot <= 0) return;
        ang[0] = 0;
        for (int i = 0; i < cd.nc; i++) { acc += fabs(cd.v[0][i]) / tot * 6.2831853; ang[i + 1] = acc; }
        int cx = (left + right) / 2, cy = (top + bottom) / 2, rad = imin(right - left, bottom - top) / 2 - 1;
        for (int dy = -rad; dy <= rad; dy++) for (int dx = -rad; dx <= rad; dx++) {
            if (dx * dx + dy * dy > rad * rad) continue;
            double a = atan2((double)dx, (double)-dy);
            if (a < 0) a += 6.2831853;
            int k = 0;
            while (k < cd.nc - 1 && a >= ang[k + 1]) k++;
            gfx_pixel(g, cx + dx, cy + dy, k_pal[k & 7]);
        }
        for (int i = 0; i < cd.nc; i++) gfx_line(g, cx, cy, cx + (int)(sin(ang[i]) * rad), cy - (int)(cos(ang[i]) * rad), COL_BLACK);
        for (int a2 = 0; a2 < 64; a2++) gfx_pixel(g, cx + (int)(sin(a2 * 0.0982) * rad), cy - (int)(cos(a2 * 0.0982) * rad), COL_BLACK);
    } else {
        double mn = 0, mx = 0;
        for (int k = 0; k < cd.ns; k++) for (int i = 0; i < cd.nc; i++) { if (cd.v[k][i] < mn) mn = cd.v[k][i]; if (cd.v[k][i] > mx) mx = cd.v[k][i]; }
        if (mx - mn < 1e-9) mx = mn + 1;
        double rng = mx - mn, mag = pow(10, floor(log10(rng))), st = mag;
        static const double mul[4] = {1, 2, 5, 10};
        for (int i = 0; i < 4; i++) { st = mul[i] * mag; if (rng / st <= 6) break; }
        mn = floor(mn / st) * st; mx = ceil(mx / st) * st;
        if (mx <= mn) mx = mn + st;
        bool hor = ch->type == 1;
        int span = hor ? right - left : bottom - top;
        gfx_hline(g, left, bottom, right - left, COL_BLACK);
        gfx_vline(g, left, top, bottom - top, COL_BLACK);
        for (double v = mn; v <= mx + st / 1000; v += st) {
            int off = (int)((v - mn) / (mx - mn) * span);
            char b[16];
            snprintf(b, sizeof(b), "%g", v);
            if (hor) {
                gfx_vline(g, left + off, top, bottom - top, COL_FACE);
                gfx_text(g, left + off - gfx_text_w(b, -1, FONT_UI) / 2, bottom + 2, b, -1, FONT_UI, COL_BLACK);
            } else {
                gfx_hline(g, left, bottom - off, right - left, COL_FACE);
                gfx_text(g, left - 4 - gfx_text_w(b, -1, FONT_UI), bottom - off - 6, b, -1, FONT_UI, COL_BLACK);
            }
        }
        double zero = (0 - mn) / (mx - mn) * span;
        int gwid = (hor ? bottom - top : right - left) / cd.nc;
        for (int i = 0; i < cd.nc; i++) {
            int base = (hor ? top : left) + i * gwid;
            if (hor) clipped_text(g, x + 2, base + gwid / 2 - 6, 46, cd.lab[i], FONT_UI);
            else clipped_text(g, base + 1, bottom + 3, gwid - 2, cd.lab[i], FONT_UI);
            for (int k = 0; k < cd.ns; k++) {
                int bw = imax(1, (gwid - 4) / cd.ns);
                int pos = (int)((cd.v[k][i] - mn) / (mx - mn) * span);
                if (ch->type == 2) {      // line
                    int px = base + gwid / 2, py = bottom - pos;
                    if (i > 0) {
                        int qx = base - gwid + gwid / 2, qy = bottom - (int)((cd.v[k][i - 1] - mn) / (mx - mn) * span);
                        gfx_line(g, qx, qy, px, py, k_pal[k]);
                    }
                    gfx_fill(g, px - 1, py - 1, 3, 3, k_pal[k]);
                } else if (hor) {
                    int by = base + 2 + k * bw, x0 = left + (int)zero, x1 = left + pos;
                    gfx_fill(g, imin(x0, x1), by, imax(1, abs(x1 - x0)), bw, k_pal[k]);
                    gfx_frame(g, imin(x0, x1), by, imax(1, abs(x1 - x0)), bw, COL_BLACK);
                } else {
                    int bx = base + 2 + k * bw, y0 = bottom - (int)zero, y1 = bottom - pos;
                    gfx_fill(g, bx, imin(y0, y1), bw, imax(1, abs(y1 - y0)), k_pal[k]);
                    gfx_frame(g, bx, imin(y0, y1), bw, imax(1, abs(y1 - y0)), COL_BLACK);
                }
            }
        }
    }
    if (selected) {
        gfx_fill(g, x - 2, y - 2, 5, 5, COL_BLACK); gfx_fill(g, x + W - 3, y - 2, 5, 5, COL_BLACK);
        gfx_fill(g, x - 2, y + H - 3, 5, 5, COL_BLACK); gfx_fill(g, x + W - 3, y + H - 3, 5, 5, COL_BLACK);
    }
}

static int chart_at(sheet_t *s, int x, int y)    // topmost chart under a canvas point, or -1
{
    for (int i = MAXCH - 1; i >= 0; i--) {
        const chart_t *h = &s->ch[s->sh][i];
        if (!h->used) continue;
        int cx = RHW + h->x - vx(s, s->left), cy = GY0 + HDR_H + h->y - s->top * RH;
        if (x >= cx - 3 && x < cx + h->w + 3 && y >= cy - 3 && y < cy + h->h + 3) return i;
    }
    return -1;
}

// ---- chart dialog
static struct { window_t *win; sheet_t *sh; widget_t *title, *rad[4]; int idx; } s_cd;

static void cd_ok(widget_t *b, int code)
{
    sheet_t *s = s_cd.sh;
    int type = ui_radio_selected(b->win, 1);
    if (type < 0) type = 0;
    if (s_cd.idx >= 0) {
        chart_t *h = &s->ch[s->sh][s_cd.idx];
        h->type = (uint8_t)type;
        strlcpy(h->title, ui_textfield_get(s_cd.title), sizeof(h->title));
    } else {
        int slot = -1;
        for (int i = 0; i < MAXCH; i++) if (!s->ch[s->sh][i].used) { slot = i; break; }
        int r1, c1, r2, c2;
        sel(s, &r1, &c1, &r2, &c2);
        if (r1 == r2 && c1 == c2) {                    // one cell: use everything on the sheet
            r1 = c1 = 0; r2 = c2 = -1;
            for (int r = 0; r < NR; r++) for (int c = 0; c < NC; c++) if (s->cell[s->sh][r][c]) { r2 = imax(r2, r); c2 = imax(c2, c); }
        }
        if (slot < 0 || r2 < 0) { msgbox(b->win, "Chart", slot < 0 ? "There are too many charts on this sheet." : "Select the cells to plot first.", MB_WARN, MB_OK); return; }
        chart_t *h = &s->ch[s->sh][slot];
        memset(h, 0, sizeof(*h));
        h->used = 1; h->type = (uint8_t)type; h->r1 = r1; h->c1 = c1; h->r2 = r2; h->c2 = c2; h->w = 280; h->h = 180;
        h->x = vx(s, s->left) + 24; h->y = s->top * RH + 12;
        strlcpy(h->title, ui_textfield_get(s_cd.title), sizeof(h->title));
        s->sel_chart = slot;
    }
    ui_invalidate(s->cv);
    wm_close(b->win);
}
static void cd_cancel(widget_t *b, int code) { wm_close(b->win); }
static void cd_destroy(window_t *w) { s_cd.win = NULL; }

static void chart_dialog(sheet_t *s, int idx)
{
    if (s_cd.win && wm_valid(s_cd.win)) { wm_activate(s_cd.win); return; }
    window_t *w = wm_create(idx >= 0 ? "Chart type" : "Chart Wizard", 300, 196, WIN_DIALOG);
    w->icon = &icon16_tasks;
    w->owner = s->win;
    w->on_destroy = cd_destroy;
    s_cd.win = w; s_cd.sh = s; s_cd.idx = idx;
    static const char *names[4] = {"&Column", "&Bar", "&Line", "&Pie"};
    ui_label(w, 12, 16, 50, 14, "&Title:");
    s_cd.title = ui_textfield(w, 62, 12, 220, idx >= 0 ? s->ch[s->sh][idx].title : "Chart", 23);
    ui_groupbox(w, 12, 42, 270, 80, "Chart type");
    for (int i = 0; i < 4; i++)
        s_cd.rad[i] = ui_radio(w, 24 + (i % 2) * 120, 62 + (i / 2) * 26, 110, names[i], 1, idx >= 0 ? s->ch[s->sh][idx].type == i : i == 0);
    widget_t *ok = ui_button(w, 126, 134, 78, 24, "OK", cd_ok);
    widget_t *ca = ui_button(w, 208, 134, 78, 24, "Cancel", cd_cancel);
    w->def_btn = ok; w->cancel_btn = ca;
    w->focus = s_cd.title;
    wm_show(w);
}

// ---------------------------------------------------------------- toolbar and painting
static const struct { const char *lbl; int cmd; } k_tb[] = {
    {"New", SC_NEW}, {"Open", SC_OPEN}, {"Save", SC_SAVE}, {NULL, 0}, {"Cut", SC_CUT}, {"Copy", SC_COPY}, {"Paste", SC_PASTE}, {NULL, 0},
    {"Sum", SC_SUM}, {"A-Z", SC_SORTA}, {"B", SC_BOLD}, {"Chart", SC_CHART},
};
#define NTB ((int)(sizeof(k_tb) / sizeof(k_tb[0])))

static void tb_geom(int i, int *x, int *w)
{
    int px = 4;
    for (int k = 0; k < i; k++) px += k_tb[k].lbl ? gfx_text_w(k_tb[k].lbl, -1, FONT_UI) + 14 : 8;
    *x = px;
    *w = k_tb[i].lbl ? gfx_text_w(k_tb[i].lbl, -1, FONT_UI) + 12 : 6;
}

static void paint(widget_t *w, gfx_t *g)
{
    sheet_t *s = w->win->user;
    int W = w->r.w, H = w->r.h, vr = vis_rows(s);
    char nm[16], txt[48];
    int r1, c1, r2, c2;
    sel(s, &r1, &c1, &r2, &c2);

    gfx_fill(g, 0, 0, W, H, COL_FACE);

    // toolbar
    for (int i = 0; i < NTB; i++) {
        int x, bw;
        tb_geom(i, &x, &bw);
        if (!k_tb[i].lbl) { gfx_vline(g, x + 2, 3, 20, 0x15); gfx_vline(g, x + 3, 3, 20, COL_WHITE); continue; }
        ui_draw_raised(g, x, 3, bw, 20);
        gfx_text(g, x + 6, 7, k_tb[i].lbl, -1, k_tb[i].cmd == SC_BOLD ? FONT_UI_BOLD : FONT_UI, COL_BLACK);
    }
    gfx_hline(g, 0, TB_H - 1, W, 0x15);

    // formula bar
    refstr(s->cr, s->cc, nm);
    ui_draw_sunken(g, 4, TB_H + 3, 70, 20);
    gfx_text(g, 9, TB_H + 7, nm, -1, FONT_UI, COL_BLACK);
    gfx_text(g, 82, TB_H + 7, "fx", -1, FONT_UI_BOLD, COL_BLACK);
    ui_draw_sunken(g, 102, TB_H + 3, W - 106, 20);
    gfx_fill(g, 104, TB_H + 5, W - 110, 16, COL_WHITE);
    {
        const char *t = s->edit ? s->buf : s->cell[s->sh][s->cr][s->cc];
        char raw[BUFN + 4];
        strlcpy(raw, t ? t : "", sizeof(raw));
        gfx_state_t st;
        gfx_save(g, &st);
        if (gfx_clip(g, 104, TB_H + 5, W - 110, 16)) {
            int x = 106 + gfx_text(g, 106, TB_H + 7, raw, -1, FONT_UI, COL_BLACK);
            if (s->edit && ui_caret_on()) gfx_vline(g, x, TB_H + 6, 14, COL_BLACK);
        }
        gfx_restore(g, &st);
    }

    // headers
    ui_draw_raised(g, 0, GY0, RHW, HDR_H);
    for (int c = s->left; c < NC; c++) {
        int x = sx_of(s, c);
        if (x >= W) break;
        char hc[2] = {(char)('A' + c), 0};
        if (c >= c1 && c <= c2) ui_draw_pressed(g, x, GY0, cw(s, c), HDR_H); else ui_draw_raised(g, x, GY0, cw(s, c), HDR_H);
        gfx_text(g, x + (cw(s, c) - gfx_text_w(hc, -1, FONT_UI)) / 2, GY0 + 3, hc, -1, FONT_UI, COL_BLACK);
    }
    for (int r = s->top; r < NR && r < s->top + vr; r++) {
        int y = sy_of(s, r);
        char hr[8];
        snprintf(hr, sizeof(hr), "%d", r + 1);
        if (r >= r1 && r <= r2) ui_draw_pressed(g, 0, y, RHW, RH); else ui_draw_raised(g, 0, y, RHW, RH);
        gfx_text(g, (RHW - gfx_text_w(hr, -1, FONT_UI)) / 2, y + 3, hr, -1, FONT_UI, COL_BLACK);
    }

    // cells
    gfx_fill(g, RHW, GY0 + HDR_H, W - RHW, vr * RH, COL_FACE);
    for (int r = s->top; r < NR && r < s->top + vr; r++) {
        for (int c = s->left; c < NC; c++) {
            int x = sx_of(s, c), y = sy_of(s, r), cwid = cw(s, c);
            if (x >= W) break;
            bool inside = r >= r1 && r <= r2 && c >= c1 && c <= c2, active = r == s->cr && c == s->cc;
            int f = s->fmt[s->sh][r][c];
            uint8_t bg = (inside && !active) ? COL_SEL : F_FILL(f) ? k_fillc[F_FILL(f)] : COL_WHITE;
            gfx_fill(g, x, y, cwid, RH, bg);
            if (s->grid) { gfx_hline(g, x, y + RH - 1, cwid, COL_FACE); gfx_vline(g, x + cwid - 1, y, RH, COL_FACE); }
            if (s->edit && active) continue;
            int al;
            cell_text(s, r, c, txt, sizeof(txt), &al);
            if (!txt[0]) continue;
            int font = (f & F_BOLD) ? FONT_UI_BOLD : FONT_UI, tw = gfx_text_w(txt, -1, font);
            gfx_state_t st;
            gfx_save(g, &st);
            if (gfx_clip(g, x + 1, y + 1, cwid - 2, RH - 2))
                gfx_text(g, al == 2 ? x + cwid - 4 - tw : al == 1 ? x + (cwid - tw) / 2 : x + 3, y + 3, txt, -1, font, COL_BLACK);
            gfx_restore(g, &st);
        }
    }
    if (s->edit) {      // the cell being edited shows the text typed so far
        int x = sx_of(s, s->cc), y = sy_of(s, s->cr);
        if (s->cr >= s->top && s->cr < s->top + vr && x < W) {
            gfx_state_t st;
            gfx_save(g, &st);
            if (gfx_clip(g, x + 1, y + 1, cw(s, s->cc) - 2, RH - 2)) gfx_text(g, x + 3, y + 3, s->buf, -1, FONT_UI, COL_BLACK);
            gfx_restore(g, &st);
        }
    }

    // charts, then the selection frame and fill handle
    gfx_state_t st;
    gfx_save(g, &st);
    if (gfx_clip(g, RHW, GY0 + HDR_H, W - RHW, vr * RH)) {
        for (int i = 0; i < MAXCH; i++) {
            const chart_t *h = &s->ch[s->sh][i];
            if (h->used) draw_chart(s, g, h, RHW + h->x - vx(s, s->left), GY0 + HDR_H + h->y - s->top * RH, i == s->sel_chart);
        }
        if (s->sel_chart < 0 && r2 >= s->top && r1 < s->top + vr) {
            int x0 = sx_of(s, c1), y0 = sy_of(s, r1), x1 = sx_of(s, c2) + cw(s, c2), y1 = sy_of(s, r2) + RH;
            gfx_frame(g, x0 - 1, y0 - 1, x1 - x0 + 2, y1 - y0 + 2, COL_BLACK);
            gfx_frame(g, x0, y0, x1 - x0, y1 - y0, COL_BLACK);
            gfx_fill(g, x1 - 3, y1 - 3, 5, 5, COL_BLACK);
            gfx_frame(g, x1 - 4, y1 - 4, 7, 7, COL_WHITE);
            gfx_fill(g, x1 - 3, y1 - 3, 5, 5, COL_BLACK);
        }
    }
    gfx_restore(g, &st);

    // sheet tabs
    int ty = H - ST_H - TAB_H;
    gfx_fill(g, 0, ty, W, TAB_H, COL_FACE);
    for (int i = 0; i < NS; i++) {
        char t[12];
        snprintf(t, sizeof(t), "Sheet%d", i + 1);
        int x = 8 + i * 64, tx = x + (62 - gfx_text_w(t, -1, i == s->sh ? FONT_UI_BOLD : FONT_UI)) / 2;
        if (i == s->sh) {
            gfx_fill(g, x, ty, 62, TAB_H - 2, COL_WHITE);
            gfx_frame(g, x, ty, 62, TAB_H - 2, COL_BLACK);
            gfx_text(g, tx, ty + 5, t, -1, FONT_UI_BOLD, COL_BLACK);
        } else {
            ui_draw_raised(g, x, ty + 2, 62, TAB_H - 4);
            gfx_text(g, tx, ty + 6, t, -1, FONT_UI, COL_BLACK);
        }
    }

    // status bar (with an AutoCalculate readout for a block of cells)
    ui_draw_sunken(g, 2, H - ST_H + 1, 100, ST_H - 3);
    gfx_text(g, 8, H - ST_H + 4, s->edit ? (pointing(s) ? "Point" : "Edit") : "Ready", -1, FONT_UI, COL_BLACK);
    if (!s->edit && (r1 != r2 || c1 != c2)) {
        double sum, mn, mx;
        int cnt;
        sel_stats(s, &sum, &cnt, &mn, &mx);
        snprintf(txt, sizeof(txt), "SUM=%.10g", sum);
        ui_draw_sunken(g, W - 160, H - ST_H + 1, 158, ST_H - 3);
        gfx_text(g, W - 154, H - ST_H + 4, txt, -1, FONT_UI, COL_BLACK);
    }
}

// ---------------------------------------------------------------- input
static void sh_command(window_t *w, int cmd);

static void move_key(sheet_t *s, int dr, int dc, bool shift)
{
    if (pointing(s)) {
        if (!s->pt) { s->pt_r = s->cr; s->pt_c = s->cc; }
        s->pt_r = imax(0, imin(NR - 1, s->pt_r + dr));
        s->pt_c = imax(0, imin(NC - 1, s->pt_c + dc));
        point_set(s, s->pt_r, s->pt_c, s->pt_r, s->pt_c);
        ui_invalidate(s->cv);
        return;
    }
    if (s->edit) { if (dr) { commit(s); goto_cell(s, s->cr + dr, s->cc, false); } return; }
    goto_cell(s, s->cr + dr, s->cc + dc, shift);
}

static bool cv_key(widget_t *w, const event_t *e)
{
    sheet_t *s = w->win->user;
    bool shift = (e->mods & MOD_SHIFT) != 0, ctrl = (e->mods & MOD_CTRL) != 0;
    int vr = vis_rows(s);
    if (ctrl && !(e->mods & MOD_ALT)) {
        int cmd = 0;
        switch (e->key) {
        case K_C: cmd = SC_COPY; break;   case K_X: cmd = SC_CUT; break;     case K_V: cmd = SC_PASTE; break;
        case K_D: cmd = SC_FILLD; break;  case K_R: cmd = SC_FILLR; break;   case K_B: cmd = SC_BOLD; break;
        case K_A: cmd = SC_ALL; break;    case K_S: cmd = SC_SAVE; break;    case K_N: cmd = SC_NEW; break;
        case K_O: cmd = SC_OPEN; break;
        default: break;
        }
        if (cmd && !s->edit) { sh_command(w->win, cmd); return true; }
        if (cmd && s->edit && (cmd == SC_SAVE)) { sh_command(w->win, cmd); return true; }
    }
    switch (e->key) {
    case K_ENTER: commit(s); goto_cell(s, s->cr + (shift ? -1 : 1), s->cc, false); return true;
    case K_TAB:   commit(s); goto_cell(s, s->cr, s->cc + (shift ? -1 : 1), false); return true;
    case K_ESC:   if (s->edit) { s->edit = false; s->pt = false; ui_invalidate(w); return true; } return false;
    case K_F2:    if (!s->edit) begin_edit(s, true); ui_invalidate(w); return true;
    case K_BKSP:  if (s->edit && s->len > 0) { s->buf[--s->len] = 0; s->pt = false; ui_invalidate(w); } return true;
    case K_DEL:   if (!s->edit) sh_command(w->win, SC_CLEAR); return true;
    case K_UP:    move_key(s, -1, 0, shift); return true;
    case K_DOWN:  move_key(s, 1, 0, shift); return true;
    case K_LEFT:  move_key(s, 0, -1, shift); return true;
    case K_RIGHT: move_key(s, 0, 1, shift); return true;
    case K_HOME:  commit(s); goto_cell(s, ctrl ? 0 : s->cr, 0, shift); return true;
    case K_END:   commit(s); goto_cell(s, s->cr, NC - 1, shift); return true;
    case K_PGUP:  commit(s); goto_cell(s, s->cr - vr, s->cc, shift); return true;
    case K_PGDN:  commit(s); goto_cell(s, s->cr + vr, s->cc, shift); return true;
    default: break;
    }
    if (!(e->mods & (MOD_CTRL | MOD_ALT)) && (unsigned char)e->chs[0] >= 32) {
        if (!s->edit) { s->sel_chart = -1; s->ar = s->cr; s->ac = s->cc; begin_edit(s, false); }
        s->pt = false;
        for (const char *c = e->chs; *c && s->len < BUFN - 1; c++) s->buf[s->len++] = *c;
        s->buf[s->len] = 0;
        ui_invalidate(w);
        return true;
    }
    return false;
}

static void ctx_cb(void *ctx, int cmd) { window_t *w = ctx; if (wm_valid(w)) sh_command(w, cmd); }

static menu_item_t m_ctx[] = {
    {"Cu&t", SC_CUT, NULL, NULL, 0}, {"&Copy", SC_COPY, NULL, NULL, 0}, {"&Paste", SC_PASTE, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0},
    {"Clear C&ontents", SC_CLEAR, NULL, NULL, 0}, {"Fill &Down", SC_FILLD, NULL, NULL, 0}, {"Fill &Right", SC_FILLR, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0},
    {"Insert C&hart...", SC_CHART, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static menu_item_t m_ctx_ch[] = {
    {"Chart &Type...", SC_CHTYPE, NULL, NULL, 0}, {"&Delete Chart", SC_CHDEL, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};

static void popup(widget_t *w, int x, int y, menu_item_t *items)
{
    rect_t c;
    wm_client_rect(w->win, &c);
    menu_popup(items, c.x + w->r.x + x, c.y + w->r.y + y, false, ctx_cb, w->win);
}

static void cv_mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    sheet_t *s = w->win->user;
    int H = w->r.h, r, c;
    chart_t *h = s->sel_chart >= 0 ? &s->ch[s->sh][s->sel_chart] : NULL;

    if (type == EV_MOUSE_UP) {
        if (s->drag == 2) do_fill(s, s->fr1, s->fc1, s->fr2, s->fc2, s->ft_r, s->ft_c);
        s->drag = 0;
        ui_capture(NULL);
        ui_invalidate(w);
        return;
    }
    if (type == EV_MOUSE_MOVE) {
        if (!s->drag) return;
        if (s->drag == 3) { s->colw[s->sh][s->drag_col] = (uint8_t)imax(16, imin(250, s->ft_r + x - s->drag_x0)); }
        else if (s->drag == 4 && h) { h->x = imax(0, x - RHW + vx(s, s->left) - s->ch_dx); h->y = imax(0, y - GY0 - HDR_H + s->top * RH - s->ch_dy); }
        else if (s->drag == 6 && h) {
            h->w = imax(100, x - (RHW + h->x - vx(s, s->left))); h->h = imax(70, y - (GY0 + HDR_H + h->y - s->top * RH));
        } else {
            cell_at(s, x, y, &r, &c);
            if (s->drag == 1) goto_cell(s, r, c, true);
            else if (s->drag == 5) point_set(s, s->pt_ar, s->pt_ac, r, c);
            else if (s->drag == 2) { s->ft_r = r; s->ft_c = c; }
        }
        ui_invalidate(w);
        return;
    }
    if (type != EV_MOUSE_DOWN) return;

    if (y < TB_H) {                                           // toolbar
        for (int i = 0; i < NTB; i++) {
            int bx, bw;
            tb_geom(i, &bx, &bw);
            if (k_tb[i].lbl && x >= bx && x < bx + bw && btn == BTN_LEFT) { sh_command(w->win, k_tb[i].cmd); return; }
        }
        return;
    }
    if (y < GY0) { if (!s->edit && btn == BTN_LEFT && x >= 102) { begin_edit(s, true); ui_invalidate(w); } return; }
    if (y >= H - ST_H - TAB_H) {                              // sheet tabs
        int i = (x - 8) / 64;
        if (y < H - ST_H && x >= 8 && i >= 0 && i < NS && i != s->sh) { commit(s); s->sh = i; s->sel_chart = -1; goto_cell(s, 0, 0, false); s->top = s->left = 0; }
        return;
    }
    if (y < GY0 + HDR_H) {                                    // column headers
        if (x < RHW) { sh_command(w->win, SC_ALL); return; }
        for (int cc = s->left; cc < NC; cc++) {
            int edge = sx_of(s, cc) + cw(s, cc);
            if (abs(x - edge) <= 3 && btn == BTN_LEFT) { s->drag = 3; s->drag_col = cc; s->drag_x0 = x; s->ft_r = cw(s, cc); ui_capture(w); return; }
        }
        c = col_at(s, x);
        if (c >= 0) { commit(s); s->sel_chart = -1; s->ar = NR - 1; s->ac = c; s->cr = 0; s->cc = c; ui_invalidate(w); }
        return;
    }
    if (x < RHW) {                                            // row headers
        r = s->top + (y - GY0 - HDR_H) / RH;
        if (r < NR) { commit(s); s->sel_chart = -1; s->ar = r; s->ac = NC - 1; s->cr = r; s->cc = 0; ui_invalidate(w); }
        return;
    }
    if (!pointing(s)) {                                       // charts
        int i = chart_at(s, x, y);
        if (i >= 0) {
            commit(s);
            s->sel_chart = i;
            chart_t *k = &s->ch[s->sh][i];
            int cx = RHW + k->x - vx(s, s->left), cy = GY0 + HDR_H + k->y - s->top * RH;
            if (btn == BTN_RIGHT) popup(w, x, y, m_ctx_ch);
            else if (x >= cx + k->w - 8 && y >= cy + k->h - 8) { s->drag = 6; ui_capture(w); }
            else { s->drag = 4; s->ch_dx = x - cx; s->ch_dy = y - cy; ui_capture(w); }
            ui_invalidate(w);
            return;
        }
    }
    if (btn == BTN_LEFT && !s->edit && s->sel_chart < 0) {    // fill handle
        int r1, c1, r2, c2;
        sel(s, &r1, &c1, &r2, &c2);
        int hx = sx_of(s, c2) + cw(s, c2), hy = sy_of(s, r2) + RH;
        if (abs(x - hx) <= 5 && abs(y - hy) <= 5) {
            s->drag = 2; s->fr1 = r1; s->fc1 = c1; s->fr2 = r2; s->fc2 = c2; s->ft_r = r2; s->ft_c = c2;
            ui_capture(w);
            return;
        }
    }
    cell_at(s, x, y, &r, &c);
    if (btn == BTN_LEFT && pointing(s)) {
        point_set(s, r, c, r, c);
        s->pt_ar = r; s->pt_ac = c; s->pt_r = r; s->pt_c = c;
        s->drag = 5;
        ui_capture(w);
        ui_invalidate(w);
        return;
    }
    s->sel_chart = -1;
    commit(s);
    if (btn == BTN_RIGHT) {
        int r1, c1, r2, c2;
        sel(s, &r1, &c1, &r2, &c2);
        if (r < r1 || r > r2 || c < c1 || c > c2) goto_cell(s, r, c, false);
        popup(w, x, y, m_ctx);
        return;
    }
    goto_cell(s, r, c, false);
    if (clicks >= 2) begin_edit(s, true);
    else { s->drag = 1; ui_capture(w); }
    ui_invalidate(w);
}

static const canvas_ops_t cv_ops = {paint, cv_key, cv_mouse};

// ---------------------------------------------------------------- menus and commands
static const menu_item_t m_file[] = {
    {"&New\tCtrl+N", SC_NEW, NULL, NULL, 0}, {"&Open...\tCtrl+O", SC_OPEN, NULL, NULL, 0}, {"&Save\tCtrl+S", SC_SAVE, NULL, NULL, 0},
    {"Save &As...", SC_SAVEAS, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0},
    {"&Import CSV...", SC_IMPCSV, NULL, NULL, 0}, {"E&xport CSV...", SC_EXPCSV, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0},
    {"E&xit", SC_EXIT, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_edit[] = {
    {"Cu&t\tCtrl+X", SC_CUT, NULL, NULL, 0}, {"&Copy\tCtrl+C", SC_COPY, NULL, NULL, 0}, {"&Paste\tCtrl+V", SC_PASTE, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0},
    {"Cle&ar\tDel", SC_CLEAR, NULL, NULL, 0}, {"Select &All\tCtrl+A", SC_ALL, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0},
    {"Fill &Down\tCtrl+D", SC_FILLD, NULL, NULL, 0}, {"Fill &Right\tCtrl+R", SC_FILLR, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0},
    {"Delete Ro&w", SC_DELROW, NULL, NULL, 0}, {"Delete Colu&mn", SC_DELCOL, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_view[] = {
    {"&Gridlines", SC_GRID, NULL, NULL, 0}, {"Show &Formulas", SC_FORM, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_ins[] = {
    {"&Rows", SC_INSROW, NULL, NULL, 0}, {"&Columns", SC_INSCOL, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0}, {"C&hart...", SC_CHART, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_align[] = {
    {"&General", SC_ALIGN, NULL, NULL, 0}, {"&Left", SC_ALIGN + 1, NULL, NULL, 0}, {"&Center", SC_ALIGN + 2, NULL, NULL, 0}, {"&Right", SC_ALIGN + 3, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_num[] = {
    {"&General", SC_NUMF, NULL, NULL, 0}, {"&0.00", SC_NUMF + 1, NULL, NULL, 0}, {"&Percent", SC_NUMF + 2, NULL, NULL, 0}, {"C&urrency", SC_NUMF + 3, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_fill[] = {
    {"&None", SC_FILL, NULL, NULL, 0}, {"&Yellow", SC_FILL + 1, NULL, NULL, 0}, {"&Green", SC_FILL + 2, NULL, NULL, 0}, {"&Blue", SC_FILL + 3, NULL, NULL, 0},
    {"&Pink", SC_FILL + 4, NULL, NULL, 0}, {"&Orange", SC_FILL + 5, NULL, NULL, 0}, {"Gr&ey", SC_FILL + 6, NULL, NULL, 0}, {"&Red", SC_FILL + 7, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_fmt[] = {
    {"&Bold\tCtrl+B", SC_BOLD, NULL, NULL, 0}, {"-", 0, NULL, NULL, 0},
    {"&Alignment", 0, m_align, NULL, 0}, {"&Number", 0, m_num, NULL, 0}, {"&Fill Colour", 0, m_fill, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_tools[] = {
    {"&AutoSum", SC_SUM, NULL, NULL, 0}, {"&Statistics...", SC_STATS, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_data[] = {
    {"Sort &Ascending", SC_SORTA, NULL, NULL, 0}, {"Sort &Descending", SC_SORTD, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t m_help[] = {{"&About Bevel Calc", SC_ABOUT, NULL, NULL, 0}, {NULL, 0, NULL, NULL, 0}};
static const menu_item_t m_bar[] = {
    {"&File", 0, m_file, NULL, 0}, {"&Edit", 0, m_edit, NULL, 0}, {"&View", 0, m_view, NULL, 0}, {"&Insert", 0, m_ins, NULL, 0},
    {"F&ormat", 0, m_fmt, NULL, 0}, {"&Tools", 0, m_tools, NULL, 0}, {"&Data", 0, m_data, NULL, 0}, {"&Help", 0, m_help, NULL, 0}, {NULL, 0, NULL, NULL, 0},
};

static void save_as(sheet_t *s, bool csv)
{
    char path[160];
    strlcpy(path, s->file, sizeof(path));
    if (!file_dialog(s->win, true, csv ? "Export CSV" : "Save as", path, sizeof(path))) return;
    const char *ext = csv ? ".csv" : ".bvlcalc";
    if (!strchr(strrchr(path, '/') ? strrchr(path, '/') : path, '.') && strlen(path) + 9 < sizeof(path)) strcat(path, ext);
    if (csv ? save_csv(s, path) : save_bvl(s, path)) { if (!csv) { strlcpy(s->file, path, sizeof(s->file)); title(s); } }
    else msgbox(s->win, "Bevel Calc", "The file could not be saved.", MB_ERROR, MB_OK);
}

static bool open_file(sheet_t *s, const char *path)
{
    bool ok = has_ext(path, ".csv") ? load_csv(s, path) : load_bvl(s, path);
    if (ok) { strlcpy(s->file, path, sizeof(s->file)); title(s); ui_invalidate(s->cv); }
    return ok;
}

static void sh_command(window_t *w, int cmd)
{
    sheet_t *s = w->user;
    char path[160], msg[160];
    commit(s);
    int r1, c1, r2, c2;
    sel(s, &r1, &c1, &r2, &c2);
    switch (cmd) {
    case SC_NEW: clear_all(s); s->file[0] = 0; title(s); break;
    case SC_OPEN:
    case SC_IMPCSV:
        strlcpy(path, s->file, sizeof(path));
        if (file_dialog(w, false, cmd == SC_OPEN ? "Open" : "Import CSV", path, sizeof(path))) {
            bool ok = cmd == SC_IMPCSV ? load_csv(s, path) : open_file(s, path);
            if (!ok) msgbox(w, "Bevel Calc", "The file could not be opened.", MB_ERROR, MB_OK);
        }
        break;
    case SC_SAVE:
        if (s->file[0]) { if (!save_bvl(s, s->file)) msgbox(w, "Bevel Calc", "The file could not be saved.", MB_ERROR, MB_OK); }
        else save_as(s, false);
        break;
    case SC_SAVEAS: save_as(s, false); break;
    case SC_EXPCSV: save_as(s, true); break;
    case SC_EXIT: wm_close(w); return;
    case SC_CUT: do_copy(s, true); break;
    case SC_COPY: do_copy(s, false); break;
    case SC_PASTE: do_paste(s); break;
    case SC_CLEAR:
        if (s->sel_chart >= 0) { s->ch[s->sh][s->sel_chart].used = 0; s->sel_chart = -1; }
        else for (int r = r1; r <= r2; r++) for (int c = c1; c <= c2; c++) set_cell(s, r, c, NULL);
        break;
    case SC_ALL: s->sel_chart = -1; s->ar = NR - 1; s->ac = NC - 1; s->cr = 0; s->cc = 0; break;
    case SC_FILLD: fill_sel(s, true); break;
    case SC_FILLR: fill_sel(s, false); break;
    case SC_INSROW: row_op(s, s->cr, true); break;
    case SC_DELROW: row_op(s, s->cr, false); break;
    case SC_INSCOL: col_op(s, s->cc, true); break;
    case SC_DELCOL: col_op(s, s->cc, false); break;
    case SC_CHART: chart_dialog(s, -1); break;
    case SC_CHTYPE: if (s->sel_chart >= 0) chart_dialog(s, s->sel_chart); break;
    case SC_CHDEL: if (s->sel_chart >= 0) { s->ch[s->sh][s->sel_chart].used = 0; s->sel_chart = -1; } break;
    case SC_SUM: autosum(s); break;
    case SC_SORTA: do_sort(s, false); break;
    case SC_SORTD: do_sort(s, true); break;
    case SC_STATS: {
        double sum, mn, mx;
        int cnt;
        sel_stats(s, &sum, &cnt, &mn, &mx);
        snprintf(msg, sizeof(msg), "Count: %d\nSum: %.10g\nAverage: %.10g\nMin: %.10g\nMax: %.10g", cnt, sum, cnt ? sum / cnt : 0.0, mn, mx);
        msgbox(w, "Statistics", msg, MB_INFO, MB_OK);
        break;
    }
    case SC_GRID: s->grid = !s->grid; break;
    case SC_FORM: s->formulas = !s->formulas; break;
    case SC_ABOUT: msgbox(w, "About Bevel Calc", "Bevel Calc 2.0\nFiles: .bvlcalc (CSV import / export).\nFormulas: + - * / < > =, A1 refs, SUM AVERAGE MIN MAX COUNT IF ABS ROUND SQRT.", MB_INFO, MB_OK); break;
    default: apply_fmt(s, cmd); break;
    }
    ui_invalidate(s->cv);
}

static void sh_resize(window_t *w)
{
    sheet_t *s = w->user;
    ui_set_rect(s->cv, 0, 0, wm_client_w(w), wm_client_h(w));
    goto_cell(s, s->cr, s->cc, true);
}

static void sh_destroy(window_t *w)
{
    sheet_t *s = w->user;
    clear_all(s);
    free(s);
    s_win = NULL;
}

void app_sheet(const char *arg)
{
    if (s_win && wm_valid(s_win)) {
        wm_activate(s_win);
        if (arg && arg[0]) open_file(s_win->user, arg);
        return;
    }
    sheet_t *s = heap_caps_calloc(1, sizeof(sheet_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s) s = calloc(1, sizeof(sheet_t));
    if (!s) return;
    s->grid = true; s->sel_chart = -1;
    window_t *w = wm_create("Bevel Calc - Book1", 620, 420, WIN_RESIZABLE);
    w->icon = &icon16_tasks;
    w->user = s;
    w->on_command = sh_command;
    w->on_resize = sh_resize;
    w->on_destroy = sh_destroy;
    s->win = w;
    s_win = w;
    wm_set_menubar(w, m_bar);
    s->cv = ui_canvas(w, 0, 0, wm_client_w(w), wm_client_h(w), &cv_ops, true);
    w->focus = s->cv;
    if (arg && arg[0]) open_file(s, arg);
    wm_show(w);
}
