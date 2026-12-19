// Browser: a small early-90s style web browser. HTTP and HTTPS, HTML as text, headings, lists,
// links, preformatted text, rules and simple search forms. No scripts, no CSS: pages are styled by
// tiny per-site .bevelcss files (see bevelcss.h), written with the Style menu / edit mode.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "wm.h"
#include "apps.h"
#include "os.h"
#include "comp.h"
#include "net.h"
#include "fsutil.h"
#include "png.h"
#include "img_preview.h"
#include "bevelcss.h"
#include <sys/stat.h>

#define MAX_PAGE (2 * 1024 * 1024)
#define URL_MAX 512
#define HIST_MAX 24
#define MARGIN 8
#define STYLE_DIR DISK_ROOT "/Styles"
#define WB_FETCH_MAX (600 * 1024)   // Wayback mode: a longer capture is cut here
#define WB_HTML_MAX  (400 * 1024)   // ... and the simplified page never exceeds this

// box styles
#define ST_BOLD 1
#define ST_MONO 2
#define ST_BIG  4
#define ST_LINK 8
#define ST_DIM  16
#define ST_HR   32
#define ST_FIELD 64
#define ST_THUMB 128

#define TH_MAX 48              // pictures shown as thumbnails on one page
#define TH_SIZE 100            // a thumbnail fits in 100 x 100
#define TH_FETCH_MAX (1024 * 1024)
enum { TH_NONE = 0, TH_READY, TH_FAIL };
typedef struct { uint8_t state, w, h; uint8_t *px; char *url; } thumb_t;
typedef struct { int32_t y; int16_t x, w; uint8_t h, style; int16_t link; uint32_t off; uint16_t len; uint16_t aux; uint8_t tag, fg, bg, ctx; } box_t;   // aux: thumbnail number; tag = BT_* of the innermost styled element, fg/bg = RGB222 or 0xFF, ctx = edit-mode block index

typedef struct {
    window_t *win;
    widget_t *b_back, *b_fwd, *b_reload, *b_home, *url_f, *view, *status;
    char url[URL_MAX];
    char title[96];
    char *src; int src_len; bool plain;
    char *text; int text_len, text_cap;
    box_t *boxes; int nbox, box_cap;
    char **links; int nlinks, link_cap;
    int doc_h, scroll, focus_link, laid_w;
    scroll_t sb; bool sb_drag;
    char *hist[HIST_MAX]; int hpos, hlen;
    // loading
    volatile bool cancel; volatile int progress; bool loading; int gen, timer;
    // Wayback mode
    bool wb; char wb_date[9]; char wb_ts[15];
    // a picture shown instead of a laid-out page
    uint8_t *img; int img_w, img_h; char img_info[96];
    // thumbnails of the pictures of the page
    bool pics, th_dirty, th_busy;
    thumb_t th[TH_MAX]; int nth, th_done, th_total;
    uint32_t th_reflow;
    // .bevelcss styling
    bc_doc_t *doc; bc_sheet_t sheet;
    char style_host[64], style_name[64], scope[32];
    bool style_on, edit, dirty;
    int sel_box, sel_tag, sel_ctx;
    char (*sels)[40]; int nsel;
} browser_t;

static browser_t *s_br;
static void br_go(browser_t *b, const char *url, bool push);
static void br_set_status(browser_t *b, const char *s);
static void br_show_link(browser_t *b);
static void st_status(browser_t *b);
static void st_save(browser_t *b);
static void st_pick(browser_t *b, int dx, int dy);
static void style_load(browser_t *b, bool force);
static bool host_of(const char *url, char *host, int n);

// ================================================================ text pool, boxes, links

static int pool_add(browser_t *b, const char *s, int n)
{
    if (b->text_len + n + 1 > b->text_cap) {
        int nc = b->text_cap ? b->text_cap * 2 : 16384;
        while (nc < b->text_len + n + 1) nc *= 2;
        char *nt = os_grow(b->text, b->text_len, nc);
        if (!nt) return -1;
        b->text = nt; b->text_cap = nc;
    }
    int off = b->text_len;
    memcpy(b->text + off, s, n);
    b->text_len += n;
    return off;
}

static box_t *box_add(browser_t *b)
{
    if (b->nbox == b->box_cap) {
        int nc = b->box_cap ? b->box_cap * 2 : 1024;
        if (nc > 60000) return NULL;
        box_t *nb = os_grow(b->boxes, b->nbox * sizeof(box_t), nc * sizeof(box_t));
        if (!nb) return NULL;
        b->boxes = nb; b->box_cap = nc;
    }
    box_t *x = &b->boxes[b->nbox++];
    memset(x, 0, sizeof(*x));
    x->link = -1;
    x->fg = x->bg = 0xFF;
    return x;
}

static int link_add(browser_t *b, const char *url)
{
    if (b->nlinks >= 4000) return -1;
    if (b->nlinks == b->link_cap) {
        int nc = b->link_cap ? b->link_cap * 2 : 128;
        char **nl = os_grow(b->links, b->nlinks * sizeof(char *), nc * sizeof(char *));
        if (!nl) return -1;
        b->links = nl; b->link_cap = nc;
    }
    char *c = heap_caps_malloc(strlen(url) + 1, MALLOC_CAP_SPIRAM);
    if (!c) return -1;
    strcpy(c, url);
    b->links[b->nlinks] = c;
    return b->nlinks++;
}

static void page_free_layout(browser_t *b)
{
    for (int i = 0; i < b->nlinks; i++) free(b->links[i]);
    b->nlinks = 0; b->nbox = 0; b->text_len = 0; b->doc_h = 0;
}

// ================================================================ URLs

static void url_resolve(const char *base, const char *href, char *out, int n)
{
    while (*href == ' ') href++;
    if (!strncasecmp(href, "http://", 7) || !strncasecmp(href, "https://", 8) || !strncasecmp(href, "file:", 5) ||
        !strncasecmp(href, "about:", 6)) { strlcpy(out, href, n); goto strip; }
    if (strchr(href, ':') && strchr(href, ':') < href + 12 && !strchr(href, '/')) { out[0] = 0; return; } // mailto:, javascript:, tel:
    {
        const char *p = strstr(base, "://");
        const char *host = p ? p + 3 : base;
        const char *path = strchr(host, '/');
        int scheme_len = p ? (int)(p - base) + 1 : 0;
        int origin_len = path ? (int)(path - base) : (int)strlen(base);
        if (href[0] == '/' && href[1] == '/') snprintf(out, n, "%.*s%s", scheme_len, base, href);
        else if (href[0] == '/') snprintf(out, n, "%.*s%s", origin_len, base, href);
        else if (href[0] == '#') { out[0] = 0; return; }
        else {
            // relative to the directory of the base (ignoring its query)
            char dir[URL_MAX];
            strlcpy(dir, base, sizeof(dir));
            char *q = strpbrk(dir + origin_len, "?#");
            if (q) *q = 0;
            if (href[0] == '?') snprintf(out, n, "%s%s", dir, href);
            else {
                char *slash = strrchr(dir + origin_len, '/');
                if (slash) slash[1] = 0; else strlcat(dir, "/", sizeof(dir));
                snprintf(out, n, "%s%s", dir, href);
            }
        }
    }
strip:
    { char *h = strchr(out, '#'); if (h) *h = 0; }
    // collapse /./ and /dir/../ in the path
    char *p = strstr(out, "://");
    char *path = p ? strchr(p + 3, '/') : NULL;
    if (path) {
        char *q = strchr(path, '?');
        char tail[URL_MAX] = "";
        if (q) { strlcpy(tail, q, sizeof(tail)); *q = 0; }
        char *r;
        while ((r = strstr(path, "/./")) != NULL) memmove(r, r + 2, strlen(r + 2) + 1);
        while ((r = strstr(path, "/../")) != NULL) {
            char *prev = r;
            while (prev > path && *--prev != '/') { }
            memmove(prev, r + 3, strlen(r + 3) + 1);
        }
        strlcat(out, tail, n);
    }
    // spaces are not allowed in a request line
    for (char *c = out; *c; c++) if (*c == ' ') *c = '+';
}

static void url_encode(const char *in, char *out, int n)
{
    int o = 0;
    for (; *in && o < n - 4; in++) {
        unsigned char c = *in;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out[o++] = c;
        else if (c == ' ') out[o++] = '+';
        else o += snprintf(out + o, 4, "%%%02X", c);
    }
    out[o] = 0;
}

// ================================================================ HTML to boxes

typedef struct {
    browser_t *b;
    int width, x, y, line_h, line_first;
    int indent;
    uint8_t style;
    int link;
    bool pre, space, in_title, gap_done;
    int bold, mono, big, dim;
    int list_depth, list_num[8];
    char word[200]; int wlen;
    char form_action[URL_MAX], form_hidden[256];
    bool skip_form;
    const bc_sheet_t *sh; bool edit;
    uint8_t tst[10]; int tdepth;
    uint8_t ctx; struct { char name[10]; uint8_t prev; } cst[24]; int cdepth;
    int img_n;                  // pictures met so far (their thumbnail numbers)
} lay_t;

// ---- sheet lookups over the open-element stack (innermost wins, then the page defaults)
static bool st_flag(const lay_t *L, uint8_t bit, bool base)
{
    if (!L->sh) return base;
    for (int i = L->tdepth - 1; i >= 0; i--) {
        const bc_props_t *p = &L->sh->t[L->tst[i]];
        if (p->set & bit) return (p->val & bit) != 0;
    }
    if (L->sh->t[BT_PAGE].set & bit) return (L->sh->t[BT_PAGE].val & bit) != 0;
    return base;
}

static void st_colors(const lay_t *L, uint8_t *fg, uint8_t *bg)
{
    *fg = *bg = 0xFF;
    if (!L->sh) return;
    bool lk = L->link >= 0;     // link text only takes the colour of the 'a' rule
    for (int i = L->tdepth - 1; i >= 0 && (*fg == 0xFF || *bg == 0xFF); i--) {
        const bc_props_t *p = &L->sh->t[L->tst[i]];
        if (*fg == 0xFF && (p->set & BC_FG) && (!lk || L->tst[i] == BT_A)) *fg = p->fg;
        if (*bg == 0xFF && (p->set & BC_BG)) *bg = p->bg;
    }
    if (*fg == 0xFF && !lk && (L->sh->t[BT_PAGE].set & BC_FG)) *fg = L->sh->t[BT_PAGE].fg;
}

static int style_font(uint8_t st) { return (st & ST_MONO) ? FONT_MONO : (st & (ST_BOLD | ST_BIG)) ? FONT_UI_BOLD : FONT_UI; }
static int style_h(uint8_t st) { return (st & ST_BIG) ? 28 : (st & ST_MONO) ? 16 : 15; }
static int text_w(const char *s, int n, uint8_t st)
{
    int w = gfx_text_w(s, n, style_font(st));
    return (st & ST_BIG) ? w * 2 : w;
}

static void lay_newline(lay_t *L, bool force)
{
    if (L->x == L->indent && !force) return;
    int h = L->line_h ? L->line_h : 15;
    // boxes shorter than the line sit on its bottom edge
    for (int i = L->line_first; i < L->b->nbox; i++) L->b->boxes[i].y = L->y + (h - L->b->boxes[i].h);
    L->y += h;
    L->x = L->indent;
    L->line_h = 0;
    L->line_first = L->b->nbox;
    L->space = false;
}

static void lay_block(lay_t *L, int gap)
{
    lay_newline(L, false);
    if (gap && !L->gap_done && L->y > MARGIN) { L->y += gap; L->gap_done = true; }
}

static void lay_box(lay_t *L, const char *s, int n, uint8_t st, int forced_w)
{
    int w = forced_w ? forced_w : text_w(s, n, st);
    int sp = L->space && L->x > L->indent ? text_w(" ", 1, st) : 0;
    if (L->x + sp + w > L->width && L->x > L->indent && !L->pre) { lay_newline(L, false); sp = 0; }
    box_t *x = box_add(L->b);
    if (!x) return;
    int off = n ? pool_add(L->b, s, n) : 0;
    if (off < 0) { L->b->nbox--; return; }
    x->x = L->x + sp; x->w = w; x->h = style_h(st); x->style = st; x->link = L->link;
    x->off = off; x->len = n;
    x->tag = L->tdepth ? L->tst[L->tdepth - 1] : BT_TEXT;
    x->ctx = L->ctx;
    st_colors(L, &x->fg, &x->bg);
    if (x->h > L->line_h) L->line_h = x->h;
    L->x += sp + w;
    L->space = false;
    L->gap_done = false;
}

static void thumb_fit(int aw, int ah, int *w, int *h)
{
    if (aw < 1 || ah < 1) { *w = *h = TH_SIZE; return; }                 // size unknown: room for a full thumbnail
    if (aw > TH_SIZE || ah > TH_SIZE) {                                 // the longer side becomes 100
        if (aw >= ah) { ah = (ah * TH_SIZE + aw / 2) / aw; aw = TH_SIZE; }
        else { aw = (aw * TH_SIZE + ah / 2) / ah; ah = TH_SIZE; }
    }
    *w = aw < 8 ? 8 : aw; *h = ah < 8 ? 8 : ah;
}

// A thumbnail takes the room of its picture once decoded; before that, the room the <img> tag announces.
static void lay_thumb(lay_t *L, int w, int h, int idx)
{
    int sp = L->space && L->x > L->indent ? gfx_text_w(" ", 1, FONT_UI) : 0;
    if (L->x + sp + w > L->width && L->x > L->indent) { lay_newline(L, false); sp = 0; }
    box_t *x = box_add(L->b);
    if (!x) return;
    x->x = L->x + sp; x->w = w; x->h = h; x->style = ST_THUMB; x->link = L->link; x->aux = (uint16_t)idx;
    if (h > L->line_h) L->line_h = h;
    L->x += sp + w;
    L->space = false;
    L->gap_done = false;
}

static uint8_t cur_style(lay_t *L)
{
    return (st_flag(L, BC_BOLD, L->bold > 0) ? ST_BOLD : 0) | (L->mono || L->pre ? ST_MONO : 0) | (st_flag(L, BC_BIG, L->big > 0) ? ST_BIG : 0) | (L->link >= 0 ? ST_LINK : 0) |
           (L->dim ? ST_DIM : 0);
}

static void lay_flush_word(lay_t *L)
{
    if (!L->wlen) return;
    if (L->in_title) {
        int tl = strlen(L->b->title);
        if (tl && tl < (int)sizeof(L->b->title) - 2) L->b->title[tl++] = ' ';
        for (int i = 0; i < L->wlen && tl < (int)sizeof(L->b->title) - 1; i++) L->b->title[tl++] = L->word[i];
        L->b->title[tl] = 0;
    } else {
        lay_box(L, L->word, L->wlen, cur_style(L), 0);
    }
    L->wlen = 0;
}

static void lay_char(lay_t *L, char c)
{
    if (L->pre) {
        if (c == '\n') { lay_flush_word(L); lay_newline(L, true); return; }
        if (c == '\t') c = ' ';
        if (L->wlen == sizeof(L->word)) lay_flush_word(L);
        L->word[L->wlen++] = c;
        return;
    }
    if (c == ' ' || c == '\n' || c == '\t' || c == '\r') { lay_flush_word(L); L->space = true; return; }
    if (L->wlen == sizeof(L->word)) lay_flush_word(L);   // very long "word": break it
    L->word[L->wlen++] = c;
}

// A Latin-1 letter or symbol the fonts can draw, as the 2 UTF-8 bytes the text functions expect. Both bytes go into the
// same word, so a line break never cuts between them.
static void lay_latin1(lay_t *L, unsigned cp)
{
    if (L->wlen + 2 > (int)sizeof(L->word)) lay_flush_word(L);
    lay_char(L, (char)(0xC0 | (cp >> 6)));
    lay_char(L, (char)(0x80 | (cp & 0x3F)));
}

// One Unicode code point: drawn as it is when the fonts have the glyph, otherwise folded to what they can show.
static void lay_codepoint(lay_t *L, unsigned cp)
{
    if (cp < 0x80) { lay_char(L, cp < 32 && cp != '\n' && cp != '\t' ? ' ' : (char)cp); return; }
    if (cp > 0xA0 && cp <= 0xFF && font_glyph_index[cp] != 0xFFFF) { lay_latin1(L, cp); return; }
    if (cp == 0x152 || cp == 0x153) { lay_char(L, cp == 0x152 ? 'O' : 'o'); lay_char(L, cp == 0x152 ? 'E' : 'e'); return; }   // OE, oe
    static const char *lat = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    if (cp == 0xA0) { lay_char(L, ' '); return; }
    if (cp >= 0xC0 && cp <= 0xFF) { lay_char(L, lat[cp - 0xC0]); return; }
    // Latvian and other Latin Extended-A letters fold to their base letter
    if (cp >= 0x100 && cp <= 0x17F) {
        static const char *exta = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiJjJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
        if (cp - 0x100 < strlen(exta)) lay_char(L, exta[cp - 0x100]); else lay_char(L, '?');
        return;
    }
    switch (cp) {
    case 0x2018: case 0x2019: case 0x201A: case 0x2032: lay_char(L, '\''); return;
    case 0x201C: case 0x201D: case 0x201E: case 0x2033: lay_char(L, '"'); return;
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015: case 0x2212: lay_char(L, '-'); return;
    case 0x2026: lay_char(L, '.'); lay_char(L, '.'); lay_char(L, '.'); return;
    case 0x2022: case 0xB7: case 0x25CF: case 0x25AA: lay_char(L, '*'); return;
    case 0xA9: lay_char(L, '('); lay_char(L, 'c'); lay_char(L, ')'); return;
    case 0xAB: lay_char(L, '<'); lay_char(L, '<'); return;
    case 0xBB: lay_char(L, '>'); lay_char(L, '>'); return;
    case 0x2192: lay_char(L, '-'); lay_char(L, '>'); return;
    case 0x2190: lay_char(L, '<'); lay_char(L, '-'); return;
    case 0x20AC: lay_char(L, 'E'); lay_char(L, 'U'); lay_char(L, 'R'); return;
    case 0xB0: lay_char(L, 'o'); return;
    case 0x200B: case 0x200C: case 0x200D: case 0xFEFF: case 0xAD: return;
    case 0x2002: case 0x2003: case 0x2009: case 0x202F: lay_char(L, ' '); return;
    }
    if (cp >= 0x80 && cp < 0xC0) return;
    lay_char(L, '?');
}

static const struct { const char *name; unsigned cp; } s_ent[] = {
    {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", 0xA0}, {"copy", 0xA9}, {"mdash", 0x2014},
    {"ndash", 0x2013}, {"hellip", 0x2026}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201C}, {"rdquo", 0x201D},
    {"bull", 0x2022}, {"middot", 0xB7}, {"laquo", 0xAB}, {"raquo", 0xBB}, {"rarr", 0x2192}, {"larr", 0x2190}, {"euro", 0x20AC},
    {"deg", 0xB0}, {"reg", 'R'}, {"trade", 'T'}, {"times", 'x'}, {"shy", 0xAD}, {"ensp", ' '}, {"emsp", ' '}, {"thinsp", ' '},
};

// The HTML names of U+00A0 .. U+00FF, in order.
static const char *const s_latin1_ent[96] = {
    "nbsp", "iexcl", "cent", "pound", "curren", "yen", "brvbar", "sect", "uml", "copy", "ordf", "laquo", "not", "shy", "reg", "macr",
    "deg", "plusmn", "sup2", "sup3", "acute", "micro", "para", "middot", "cedil", "sup1", "ordm", "raquo", "frac14", "frac12", "frac34", "iquest",
    "Agrave", "Aacute", "Acirc", "Atilde", "Auml", "Aring", "AElig", "Ccedil", "Egrave", "Eacute", "Ecirc", "Euml", "Igrave", "Iacute", "Icirc", "Iuml",
    "ETH", "Ntilde", "Ograve", "Oacute", "Ocirc", "Otilde", "Ouml", "times", "Oslash", "Ugrave", "Uacute", "Ucirc", "Uuml", "Yacute", "THORN", "szlig",
    "agrave", "aacute", "acirc", "atilde", "auml", "aring", "aelig", "ccedil", "egrave", "eacute", "ecirc", "euml", "igrave", "iacute", "icirc", "iuml",
    "eth", "ntilde", "ograve", "oacute", "ocirc", "otilde", "ouml", "divide", "oslash", "ugrave", "uacute", "ucirc", "uuml", "yacute", "thorn", "yuml",
};

// Decode text (entities, UTF-8) from s[0..n) into the layout.
static void lay_text(lay_t *L, const char *s, int n)
{
    for (int i = 0; i < n;) {
        unsigned char c = s[i];
        if (c == '&') {
            int j = i + 1;
            unsigned cp = 0;
            bool ok = false;
            if (j < n && s[j] == '#') {
                j++;
                if (j < n && (s[j] == 'x' || s[j] == 'X')) { j++; while (j < n && isxdigit((unsigned char)s[j]) && j - i < 10) { cp = cp * 16 + (isdigit((unsigned char)s[j]) ? s[j] - '0' : (tolower((unsigned char)s[j]) - 'a' + 10)); j++; ok = true; } }
                else while (j < n && isdigit((unsigned char)s[j]) && j - i < 10) { cp = cp * 10 + (s[j] - '0'); j++; ok = true; }
            } else {
                int k = j;
                while (k < n && isalnum((unsigned char)s[k]) && k - j < 10) k++;
                for (int e = 0; e < (int)(sizeof(s_ent) / sizeof(s_ent[0])); e++) {
                    if ((int)strlen(s_ent[e].name) == k - j && !strncmp(s + j, s_ent[e].name, k - j)) { cp = s_ent[e].cp; ok = true; break; }
                }
                for (int e = 0; !ok && e < 96; e++) {
                    if ((int)strlen(s_latin1_ent[e]) == k - j && !strncmp(s + j, s_latin1_ent[e], k - j)) { cp = 0xA0 + e; ok = true; }
                }
                if (!ok && k - j == 5 && !strncasecmp(s + j, "oelig", 5)) { cp = s[j] == 'O' ? 0x152 : 0x153; ok = true; }
                j = k;
            }
            if (ok) { if (j < n && s[j] == ';') j++; lay_codepoint(L, cp); i = j; continue; }
            lay_char(L, '&'); i++;
            continue;
        }
        if (c < 0x80) { lay_codepoint(L, c); i++; continue; }
        // UTF-8
        unsigned cp = 0xFFFD;
        int len = 1;
        if ((c & 0xE0) == 0xC0 && i + 1 < n) { cp = (c & 0x1F) << 6 | (s[i + 1] & 0x3F); len = 2; }
        else if ((c & 0xF0) == 0xE0 && i + 2 < n) { cp = (c & 0x0F) << 12 | (s[i + 1] & 0x3F) << 6 | (s[i + 2] & 0x3F); len = 3; }
        else if ((c & 0xF8) == 0xF0 && i + 3 < n) { cp = 0x1F000; len = 4; }
        else cp = c;    // stray Latin-1 byte
        if (len == 4) { i += 4; continue; }   // emoji and the like: drop
        lay_codepoint(L, cp);
        i += len;
    }
}

// Find attribute 'name' in the tag text; copies its value (entities for &amp; decoded).
static bool get_attr(const char *tag, int n, const char *name, char *out, int out_n)
{
    int nl = strlen(name);
    for (int i = 0; i + nl < n; i++) {
        if (!isspace((unsigned char)tag[i])) continue;
        if (strncasecmp(tag + i + 1, name, nl)) continue;
        int j = i + 1 + nl;
        while (j < n && isspace((unsigned char)tag[j])) j++;
        if (j >= n || tag[j] != '=') continue;
        j++;
        while (j < n && isspace((unsigned char)tag[j])) j++;
        char q = 0;
        if (j < n && (tag[j] == '"' || tag[j] == '\'')) q = tag[j++];
        int o = 0;
        while (j < n && o < out_n - 1 && (q ? tag[j] != q : (!isspace((unsigned char)tag[j]) && tag[j] != '>'))) {
            if (tag[j] == '&' && !strncmp(tag + j, "&amp;", 5)) { out[o++] = '&'; j += 5; continue; }
            if (tag[j] != '\n' && tag[j] != '\r' && tag[j] != '\t') out[o++] = tag[j];
            j++;
        }
        out[o] = 0;
        return true;
    }
    out[0] = 0;
    return false;
}

static bool tag_is(const char *name, int n, const char *want) { return (int)strlen(want) == n && !strncasecmp(name, want, n); }
static bool tag_in(const char *name, int n, const char *list)
{
    for (const char *p = list; *p;) {
        const char *q = strchr(p, ' ');
        int l = q ? (int)(q - p) : (int)strlen(p);
        if (l == n && !strncasecmp(p, name, n)) return true;
        if (!q) break;
        p = q + 1;
    }
    return false;
}

// ================================================================ Wayback helpers

// Does this <img src> point to a PNG or JPEG picture we can show? (queries and fragments are ignored)
static bool src_is_img(const char *s)
{
    if (!s || !s[0] || !strncasecmp(s, "data:", 5)) return false;
    int n = 0;
    while (s[n] && s[n] != '?' && s[n] != '#') n++;
    return (n >= 4 && (!strncasecmp(s + n - 4, ".png", 4) || !strncasecmp(s + n - 4, ".jpg", 4) || !strncasecmp(s + n - 4, ".jpe", 4))) ||
           (n >= 5 && !strncasecmp(s + n - 5, ".jpeg", 5));
}

// Parses "2005-06-15", "15.06.2005", "20050615", "2005-06", "2005" into YYYYMMDD.
static bool wb_parse_date(const char *in, char *out)
{
    int g[4], gl[4], ng = 0;
    const char *p = in;
    while (*p && ng < 4) {
        if (!isdigit((unsigned char)*p)) { p++; continue; }
        int v = 0, l = 0;
        while (isdigit((unsigned char)*p)) { if (l < 8) v = v * 10 + (*p - '0'); l++; p++; }
        g[ng] = v; gl[ng] = l; ng++;
    }
    int y = 0, m = 1, d = 1;
    if (ng == 1) {
        if (gl[0] == 4) y = g[0];
        else if (gl[0] == 6) { y = g[0] / 100; m = g[0] % 100; }
        else if (gl[0] == 8) { y = g[0] / 10000; m = g[0] / 100 % 100; d = g[0] % 100; }
        else return false;
    } else if (ng == 2) {
        if (gl[0] == 4) { y = g[0]; m = g[1]; }
        else if (gl[1] == 4) { m = g[0]; y = g[1]; }
        else return false;
    } else if (ng == 3) {
        if (gl[0] == 4) { y = g[0]; m = g[1]; d = g[2]; }
        else if (gl[2] == 4) { d = g[0]; m = g[1]; y = g[2]; }
        else return false;
    } else return false;
    if (y < 1996 || y > 2099 || m < 1 || m > 12 || d < 1 || d > 31) return false;
    snprintf(out, 9, "%04d%02d%02d", y, m, d);
    return true;
}

// "20050615" or "20050615142200" -> "2005-06-15" / "2005-06-15 14:22"
static void wb_fmt(const char *ts, char *out, int n)
{
    if (strlen(ts) >= 14) snprintf(out, n, "%.4s-%.2s-%.2s %.2s:%.2s", ts, ts + 4, ts + 6, ts + 8, ts + 10);
    else snprintf(out, n, "%.4s-%.2s-%.2s", ts, ts + 4, ts + 6);
}

static bool wb_ask_date(browser_t *b)
{
    char buf[24];
    wb_fmt(b->wb_date, buf, sizeof(buf));
    for (;;) {
        if (!inputbox(b->win, "Wayback Machine", "Date to visit (YYYY-MM-DD or DD.MM.YYYY):", buf, sizeof(buf))) return false;
        char d[9];
        if (wb_parse_date(buf, d)) { memcpy(b->wb_date, d, 9); return true; }
        msgbox(b->win, "Wayback Machine", "That date is not valid. Years from 1996 to 2099 are accepted.", MB_WARN, MB_OK);
    }
}

static void wb_change_date(browser_t *b)
{
    if (!wb_ask_date(b)) return;
    if (!strncasecmp(b->url, "http", 4)) { char u[URL_MAX]; strlcpy(u, b->url, sizeof(u)); br_go(b, u, false); }
    else br_set_status(b, "Date set: it applies to the next address you open");
}

// Wayback availability API: the capture closest to 'date' (YYYYMMDD). Fills ts (14 digits).
static bool wb_closest(const char *url, const char *date, char *ts, volatile bool *cancel)
{
    char *enc = malloc(1500), *api = malloc(1800);
    if (!enc || !api) { free(enc); free(api); return false; }
    url_encode(url, enc, 1500);
    snprintf(api, 1800, "https://archive.org/wayback/available?url=%s&timestamp=%s", enc, date);
    char *body = NULL; int len = 0;
    int st = net_fetch(api, &body, &len, NULL, 0, NULL, 0, 16 * 1024, cancel, NULL);
    free(enc); free(api);
    bool ok = false;
    if (st == 200 && body) {
        const char *c = strstr(body, "\"closest\"");
        const char *t = c ? strstr(c, "\"timestamp\"") : NULL;
        if (t) {
            t += 11;
            while (*t && !isdigit((unsigned char)*t)) t++;
            int k = 0;
            while (isdigit((unsigned char)t[k]) && k < 14) { ts[k] = t[k]; k++; }
            ts[k] = 0;
            ok = (k == 14);
        }
    }
    free(body);
    return ok;
}

// Simplifies an HTML page so that it needs little memory: drops the head (except the title), scripts,
// styles, comments, images, frames and most attributes, collapses white space, and caps the size.
// Returns a new PSRAM buffer, or NULL when there is no memory.
static char *wb_simplify(const char *s, int n, bool cut_in, int *out_len)
{
    static const char *const skip_names[] = {"script", "style", "svg", "noscript", "iframe", "object", "canvas", "video", "audio", "template", "select", "applet"};
    static const char *const keep = "br hr h1 h2 h3 h4 h5 h6 p div section article header footer nav main aside figure figcaption address center "
                                    "table dl fieldset details summary tr dt caption td th dd b strong code tt kbd samp pre blockquote ul ol li";
    int cap = n + n / 4 + 256;
    int limit = (cap < WB_HTML_MAX ? cap : WB_HTML_MAX) - 160;     // room for the closing notice
    char *o = heap_caps_malloc(cap + 1, MALLOC_CAP_SPIRAM);
    if (!o) return NULL;
    int w = 0, i = 0, pre = 0;
    bool sp = true, in_head = false, in_title = false, in_a = false, cut = cut_in;
    const char *skip = NULL;
    char val[URL_MAX], val2[URL_MAX];
#define PUT(c) do { if (w >= limit) { cut = true; goto done; } o[w++] = (c); } while (0)
#define PUTS(str) do { for (const char *q_ = (str); *q_; q_++) PUT(*q_); } while (0)
    while (i < n) {
        if (s[i] != '<') {
            int j = i;
            while (j < n && s[j] != '<') j++;
            if (!skip && (!in_head || in_title)) {
                for (int k = i; k < j; k++) {
                    unsigned char ch = s[k];
                    if (pre) { PUT(ch); continue; }
                    if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') { if (!sp) { PUT(' '); sp = true; } }
                    else { PUT(ch); sp = false; }
                }
            }
            i = j;
            continue;
        }
        if (i + 3 < n && !strncmp(s + i, "<!--", 4)) {
            const char *e = strstr(s + i + 4, "-->");
            i = e ? (int)(e - s) + 3 : n;
            continue;
        }
        int j = i + 1;
        bool closing = j < n && s[j] == '/';
        if (closing) j++;
        if (j >= n || !(isalpha((unsigned char)s[j]) || s[j] == '!' || s[j] == '?')) { if (!skip && !in_head) PUT('<'); i++; continue; }
        int k = j;
        char q = 0;
        while (k < n && (q || s[k] != '>')) {
            if (q) { if (s[k] == q) q = 0; }
            else if (s[k] == '"' || s[k] == '\'') q = s[k];
            k++;
            if (k - j > 4000) break;
        }
        int nl = 0;
        while (j + nl < k && isalnum((unsigned char)s[j + nl])) nl++;
        const char *tg = s + j;
        int tn = k - j;
        i = k < n ? k + 1 : n;
        if (*tg == '!' || *tg == '?') continue;     // doctype, xml header

        if (skip) { if (closing && tag_is(tg, nl, skip)) skip = NULL; continue; }
        if (!closing) {
            bool found = false;
            for (int t = 0; t < (int)(sizeof(skip_names) / sizeof(skip_names[0])); t++)
                if (tag_is(tg, nl, skip_names[t])) { found = true; if (!(k > j && s[k - 1] == '/')) skip = skip_names[t]; }
            if (found) continue;
        }
        if (tag_is(tg, nl, "head")) { in_head = !closing; continue; }
        if (tag_is(tg, nl, "title")) { in_title = !closing; PUTS(closing ? "</title>" : "<title>"); continue; }
        if (in_head) {
            if (closing || tag_in(tg, nl, "meta link base html")) continue;
            in_head = false;        // a page without </head>: the body has begun
        }
        if (tag_in(tg, nl, keep)) {
            if (tag_is(tg, nl, "pre")) { pre += closing ? -1 : 1; if (pre < 0) pre = 0; }
            PUT('<'); if (closing) PUT('/');
            for (int t = 0; t < nl; t++) PUT(tolower((unsigned char)tg[t]));
            PUT('>');
            sp = true;
            continue;
        }
        if (tag_is(tg, nl, "a")) {
            if (closing) { in_a = false; PUTS("</a>"); continue; }
            in_a = true;
            if (get_attr(tg, tn, "href", val, sizeof(val)) && val[0] && val[0] != '#' && !strchr(val, '"') &&
                strncasecmp(val, "javascript:", 11) && strncasecmp(val, "data:", 5)) {
                PUTS("<a href=\""); PUTS(val); PUTS("\">");
            } else PUTS("<a>");
            continue;
        }
        if (tag_is(tg, nl, "img") && !closing) {
            get_attr(tg, tn, "alt", val, sizeof(val));
            val2[0] = 0;
            get_attr(tg, tn, "src", val2, sizeof(val2));
            if (!src_is_img(val2) || strchr(val2, '"')) val2[0] = 0;
            if (val[0] || in_a || val2[0]) {
                val[60] = 0;
                for (char *c = val; *c; c++) if (*c == '"' || *c == '<' || *c == '>') *c = '\'';
                PUTS("<img alt=\""); PUTS(val); PUTS("\"");
                if (val2[0]) {
                    PUTS(" src=\""); PUTS(val2); PUTS("\"");
                    // keep a numeric size: it tells the layout how much room the thumbnail takes
                    char wv[12], hv[12];
                    get_attr(tg, tn, "width", wv, sizeof(wv));
                    get_attr(tg, tn, "height", hv, sizeof(hv));
                    if (wv[0] && hv[0] && strspn(wv, "0123456789") == strlen(wv) && strspn(hv, "0123456789") == strlen(hv)) {
                        PUTS(" width=\""); PUTS(wv); PUTS("\" height=\""); PUTS(hv); PUTS("\"");
                    }
                }
                PUTS(">");
            }
            continue;
        }
        if (tag_is(tg, nl, "form")) {
            if (closing) { PUTS("</form>"); continue; }
            get_attr(tg, tn, "action", val, sizeof(val));
            get_attr(tg, tn, "method", val2, sizeof(val2));
            if (strchr(val, '"')) val[0] = 0;
            PUTS("<form action=\""); PUTS(val); PUTS("\" method=\""); PUTS(strcasecmp(val2, "post") ? "get" : "post"); PUTS("\">");
            continue;
        }
        if (tag_is(tg, nl, "input") && !closing) {
            char type[16], name[64];
            get_attr(tg, tn, "type", type, sizeof(type));
            get_attr(tg, tn, "name", name, sizeof(name));
            if (name[0] && !strchr(name, '"') && (!type[0] || !strcasecmp(type, "text") || !strcasecmp(type, "search") || !strcasecmp(type, "hidden"))) {
                get_attr(tg, tn, "value", val, sizeof(val));
                val[96] = 0;
                if (strchr(val, '"')) val[0] = 0;
                PUTS("<input type=\""); PUTS(type[0] ? type : "text"); PUTS("\" name=\""); PUTS(name); PUTS("\" value=\""); PUTS(val); PUTS("\">");
            }
            continue;
        }
        // every other tag (font, span, i, em, ...) carries nothing the browser shows: dropped
    }
done:
    if (cut) {
        const char *note = "<hr><p><b>[This page was shortened to fit in memory.]</b></p>";
        memcpy(o + w, note, strlen(note));
        w += strlen(note);
    }
    o[w] = 0;
    *out_len = w;
    return o;
#undef PUT
#undef PUTS
}

static void lay_tag_base(lay_t *L, const char *tag, int n, bool closing)
{
    int nl = 0;
    while (nl < n && (isalnum((unsigned char)tag[nl]))) nl++;
    if (!nl) return;
    browser_t *b = L->b;
    char val[URL_MAX], url[URL_MAX];

    if (tag_is(tag, nl, "title")) { lay_flush_word(L); L->in_title = !closing; return; }
    if (tag_is(tag, nl, "br")) { lay_flush_word(L); lay_newline(L, true); return; }
    if (tag_is(tag, nl, "hr")) {
        lay_flush_word(L); lay_block(L, 4);
        box_t *x = box_add(b);
        if (x) { x->x = L->indent; x->w = L->width - L->indent; x->h = 8; x->style = ST_HR; x->y = L->y; }
        L->line_h = 8; L->x = L->indent + 1; lay_newline(L, false);
        return;
    }
    if (tag_in(tag, nl, "h1 h2")) { lay_flush_word(L); lay_block(L, 10); L->big += closing ? -1 : 1; if (L->big < 0) L->big = 0; if (closing) lay_block(L, 6); return; }
    if (tag_in(tag, nl, "h3 h4 h5 h6")) { lay_flush_word(L); lay_block(L, 8); L->bold += closing ? -1 : 1; if (L->bold < 0) L->bold = 0; if (closing) lay_block(L, 4); return; }
    if (tag_in(tag, nl, "p div section article header footer nav main aside figure figcaption address center table dl fieldset details summary")) {
        lay_flush_word(L); lay_block(L, tag_is(tag, nl, "p") || tag_is(tag, nl, "table") ? 7 : 0); return;
    }
    if (tag_in(tag, nl, "tr dt caption")) { lay_flush_word(L); lay_block(L, 0); return; }
    if (tag_in(tag, nl, "td th dd")) {
        lay_flush_word(L);
        if (!closing && L->x > L->indent) { L->space = true; lay_box(L, " ", 1, 0, 12); }
        if (tag_is(tag, nl, "th")) { L->bold += closing ? -1 : 1; if (L->bold < 0) L->bold = 0; }
        return;
    }
    if (tag_in(tag, nl, "b strong")) { lay_flush_word(L); L->bold += closing ? -1 : 1; if (L->bold < 0) L->bold = 0; return; }
    if (tag_in(tag, nl, "code tt kbd samp")) { lay_flush_word(L); L->mono += closing ? -1 : 1; if (L->mono < 0) L->mono = 0; return; }
    if (tag_is(tag, nl, "pre")) { lay_flush_word(L); lay_block(L, 6); L->pre = !closing; return; }
    if (tag_is(tag, nl, "blockquote")) { lay_flush_word(L); lay_block(L, 6); L->indent += closing ? -20 : 20; if (L->indent < MARGIN) L->indent = MARGIN; L->x = L->indent; return; }
    if (tag_in(tag, nl, "ul ol")) {
        lay_flush_word(L); lay_block(L, L->list_depth ? 0 : 6);
        if (!closing) {
            if (L->list_depth < 8) L->list_num[L->list_depth] = tag_is(tag, nl, "ol") ? 1 : 0;
            L->list_depth++; L->indent += 18;
        } else if (L->list_depth > 0) { L->list_depth--; L->indent -= 18; }
        if (L->indent < MARGIN) L->indent = MARGIN;
        L->x = L->indent;
        return;
    }
    if (tag_is(tag, nl, "li")) {
        lay_flush_word(L);
        if (closing) return;
        lay_block(L, 0);
        char bullet[8] = "*";
        int d = L->list_depth > 0 && L->list_depth <= 8 ? L->list_depth - 1 : -1;
        if (d >= 0 && L->list_num[d]) snprintf(bullet, sizeof(bullet), "%d.", L->list_num[d]++);
        int save = L->indent;
        L->x = L->indent - 16 < MARGIN ? MARGIN : L->indent - 16;
        int lk = L->link; L->link = -1;
        lay_box(L, bullet, strlen(bullet), 0, 0);
        L->link = lk;
        L->x = save;
        return;
    }
    if (tag_is(tag, nl, "a")) {
        lay_flush_word(L);
        if (closing) { L->link = -1; return; }
        L->link = -1;
        if (get_attr(tag, n, "href", val, sizeof(val)) && val[0]) {
            url_resolve(b->url, val, url, sizeof(url));
            if (url[0]) L->link = link_add(b, url);
        }
        return;
    }
    if (tag_is(tag, nl, "img")) {
        lay_flush_word(L);
        if (closing) return;
        char alt[80], purl[URL_MAX] = "", wv[16] = "", hv[16] = "";
        get_attr(tag, n, "alt", alt, sizeof(alt));
        int saved_link = L->link, idx = -1;
        bool is_pic = get_attr(tag, n, "src", val, sizeof(val)) && src_is_img(val);
        if (is_pic) url_resolve(b->url, val, purl, sizeof(purl));
        if (is_pic && purl[0] && b->pics && L->img_n < TH_MAX) {
            idx = L->img_n++;
            thumb_t *t = &b->th[idx];
            if (!t->url) {
                t->url = heap_caps_malloc(strlen(purl) + 1, MALLOC_CAP_SPIRAM);
                if (t->url) strcpy(t->url, purl);
            }
            if (idx + 1 > b->nth) b->nth = idx + 1;
        }
        if (idx >= 0 && b->th[idx].url && b->th[idx].state != TH_FAIL) {
            // a thumbnail: the picture itself, small; a click enlarges it
            int w, h;
            if (b->th[idx].state == TH_READY) { w = b->th[idx].w; h = b->th[idx].h; }
            else {
                get_attr(tag, n, "width", wv, sizeof(wv));
                get_attr(tag, n, "height", hv, sizeof(hv));
                thumb_fit(strchr(wv, '%') ? 0 : atoi(wv), strchr(hv, '%') ? 0 : atoi(hv), &w, &h);
            }
            if (saved_link < 0) { char tl[16]; snprintf(tl, sizeof(tl), "thumb:%d", idx); L->link = link_add(b, tl); }
            lay_thumb(L, w, h, idx);
            L->space = true;
            L->link = saved_link;
            return;
        }
        // no thumbnail (pictures off, failed, or not a picture we know): a [text] placeholder; for a picture that is
        // not inside a link, the placeholder opens the picture itself
        if (saved_link < 0 && is_pic && purl[0]) L->link = link_add(b, purl);
        if (!alt[0]) { if (L->link < 0) return; strcpy(alt, "image"); }
        L->dim++;
        lay_char(L, '[');
        lay_text(L, alt, strlen(alt));
        lay_char(L, ']');
        lay_flush_word(L);
        L->dim--;
        L->space = true;
        L->link = saved_link;
        return;
    }
    if (tag_is(tag, nl, "form")) {
        lay_flush_word(L); lay_block(L, 4);
        L->form_action[0] = 0; L->form_hidden[0] = 0; L->skip_form = false;
        if (!closing) {
            get_attr(tag, n, "action", val, sizeof(val));
            url_resolve(b->url, val[0] ? val : b->url, L->form_action, sizeof(L->form_action));
            char *q = strchr(L->form_action, '?');
            if (q) *q = 0;
            char method[12];
            get_attr(tag, n, "method", method, sizeof(method));
            L->skip_form = !strcasecmp(method, "post");
        }
        return;
    }
    if (tag_is(tag, nl, "input") && !closing && L->form_action[0] && !L->skip_form) {
        char type[16], name[64];
        get_attr(tag, n, "type", type, sizeof(type));
        get_attr(tag, n, "name", name, sizeof(name));
        if (!strcasecmp(type, "hidden")) {
            char v[96], ev[128], en[96];
            get_attr(tag, n, "value", v, sizeof(v));
            url_encode(name, en, sizeof(en));
            url_encode(v, ev, sizeof(ev));
            if (name[0] && strlen(L->form_hidden) + strlen(en) + strlen(ev) + 3 < sizeof(L->form_hidden)) {
                strlcat(L->form_hidden, en, sizeof(L->form_hidden));
                strlcat(L->form_hidden, "=", sizeof(L->form_hidden));
                strlcat(L->form_hidden, ev, sizeof(L->form_hidden));
                strlcat(L->form_hidden, "&", sizeof(L->form_hidden));
            }
        } else if (name[0] && (!type[0] || !strcasecmp(type, "text") || !strcasecmp(type, "search"))) {
            // a text box: activating it asks for the text and submits the form
            lay_flush_word(L);
            char en[96];
            url_encode(name, en, sizeof(en));
            snprintf(url, sizeof(url), "form:%s?%s%s=", L->form_action, L->form_hidden, en);
            int lk = L->link;
            L->link = link_add(b, url);
            L->space = true;
            box_t *before = b->nbox ? &b->boxes[b->nbox - 1] : NULL;
            (void)before;
            lay_box(L, " Type here and press Enter ", 27, ST_FIELD, 180);
            L->link = lk;
            L->space = true;
        }
        return;
    }
}

// ================================================================ .bevelcss in the layout

static void ts_push(lay_t *L, int id)
{
    bool soft = id == BT_P || id == BT_LI || id == BT_TD || id == BT_TH;    // often left unclosed
    if (soft && L->tdepth && L->tst[L->tdepth - 1] == id) return;
    if (L->tdepth < (int)sizeof(L->tst)) L->tst[L->tdepth++] = id;
}

static void ts_pop(lay_t *L, int id)
{
    for (int i = L->tdepth - 1; i >= 0; i--) if (L->tst[i] == id) { L->tdepth = i; return; }
}

static void ts_end_blocks(lay_t *L)
{
    while (L->tdepth) {
        int t = L->tst[L->tdepth - 1];
        if (t == BT_P || t == BT_LI || t == BT_TD || t == BT_TH) L->tdepth--; else break;
    }
}

static void lay_rule(lay_t *L)
{
    lay_flush_word(L); lay_block(L, 2);
    box_t *x = box_add(L->b);
    if (x) { x->x = L->indent; x->w = L->width - L->indent; x->h = 8; x->style = ST_HR; x->y = L->y; }
    L->line_h = 8; L->x = L->indent + 1; lay_newline(L, false);
}

// Edit mode: remember "tag.class" / "tag#id" of the enclosing blocks so a click can offer "hide this block".
static int sel_index(browser_t *b, const char *sel)
{
    if (!b->sels) { b->sels = heap_caps_calloc(255, 40, MALLOC_CAP_SPIRAM); if (!b->sels) return 0; }
    for (int i = 0; i < b->nsel; i++) if (!strcmp(b->sels[i], sel)) return i + 1;
    if (b->nsel >= 254) return 0;
    strlcpy(b->sels[b->nsel], sel, 40);
    return ++b->nsel;
}

static void lay_ctx(lay_t *L, const char *tag, int n, int nl, bool closing)
{
    if (!tag_in(tag, nl, "div table section nav aside header footer ul ol figure form span sup")) return;
    if (closing) {
        for (int i = L->cdepth - 1; i >= 0; i--)
            if ((int)strlen(L->cst[i].name) == nl && !strncasecmp(L->cst[i].name, tag, nl)) { L->ctx = L->cst[i].prev; L->cdepth = i; return; }
        return;
    }
    if (n > 0 && tag[n - 1] == '/') return;
    if (L->cdepth >= 24 || nl >= (int)sizeof(L->cst[0].name)) return;
    memcpy(L->cst[L->cdepth].name, tag, nl); L->cst[L->cdepth].name[nl] = 0;
    L->cst[L->cdepth].prev = L->ctx;
    L->cdepth++;
    char cls[64], id[40], sel[40];
    get_attr(tag, n, "class", cls, sizeof(cls));
    get_attr(tag, n, "id", id, sizeof(id));
    char *sp = strchr(cls, ' '); if (sp) *sp = 0;
    int k = 0;
    for (; k < nl; k++) sel[k] = tolower((unsigned char)tag[k]);
    if (cls[0] && strlen(cls) < 24) snprintf(sel + k, sizeof(sel) - k, ".%s", cls);
    else if (id[0] && strlen(id) < 24) snprintf(sel + k, sizeof(sel) - k, "#%s", id);
    else return;
    int ix = sel_index(L->b, sel);
    if (ix) L->ctx = ix;
}

// Styled elements: spacing / rules around them and the open-element stack. Colours, bold and big are read
// from that stack when a word is laid out (lay_box, cur_style).
static void lay_tag(lay_t *L, const char *tag, int n, bool closing)
{
    int nl = 0;
    while (nl < n && isalnum((unsigned char)tag[nl])) nl++;
    if (!nl) return;
    if (L->edit) lay_ctx(L, tag, n, nl, closing);
    int bt = L->sh ? bc_tag_id(tag, nl) : -1;
    if (bt < BT_H1) bt = -1;
    const bc_props_t *p = bt >= 0 ? &L->sh->t[bt] : NULL;
    if (bt >= 0 && !closing) {
        lay_flush_word(L);
        if (p->set & BC_GAP) lay_block(L, p->gap);
        if ((p->set & BC_LB) && (p->val & BC_LB)) lay_rule(L);
    }
    lay_tag_base(L, tag, n, closing);
    if (bt >= 0) {
        if (!closing) ts_push(L, bt);
        else { ts_pop(L, bt); if ((p->set & BC_LA) && (p->val & BC_LA)) lay_rule(L); }
    }
    if (closing && L->sh && tag_in(tag, nl, "ul ol table tr dl")) ts_end_blocks(L);
}

// Does this opening tag start an element the sheet hides? Void tags are just skipped; otherwise the
// name and kind are stored so the layout loop can skip to the matching close.
static bool hide_start(const bc_sheet_t *sh, const char *tag, int n, int nl, char *name, int *hn, bool *soft)
{
    char cls[96], id[48];
    get_attr(tag, n, "class", cls, sizeof(cls));
    get_attr(tag, n, "id", id, sizeof(id));
    if (!bc_hide_match(sh, tag, nl, cls, id)) return false;
    if (nl >= 12 || (n > 0 && tag[n - 1] == '/') || tag_in(tag, nl, "br hr img input meta link wbr col area base param source track")) return true;
    memcpy(name, tag, nl); name[nl] = 0;
    *hn = nl;
    *soft = tag_in(tag, nl, "p li td th tr dt dd option");
    return true;
}

static void page_layout(browser_t *b, int width)
{
    page_free_layout(b);
    b->title[0] = 0;
    b->laid_w = width;
    lay_t *L = calloc(1, sizeof(lay_t));
    if (!L) return;
    L->b = b; L->width = width - MARGIN; L->indent = MARGIN; L->x = MARGIN; L->y = MARGIN; L->link = -1;
    L->sh = b->style_on ? &b->sheet : NULL;
    L->edit = b->edit;
    b->nsel = 0;
    const char *s = b->src;
    int n = b->src_len;
    if (!s) n = 0;
    if (b->plain) {
        L->pre = true;
        for (int i = 0; i < n; i++) lay_codepoint(L, (unsigned char)s[i] < 0x80 ? (unsigned char)s[i] : '?');
    } else {
        int i = 0;
        const char *skip_until = NULL;      // inside <script>, <style>, ...
        char hid[12]; int hid_n = 0, hid_d = 0; bool hid_soft = false;   // inside an element hidden by the sheet
        while (i < n) {
            if (s[i] != '<') {
                int j = i;
                while (j < n && s[j] != '<') j++;
                if (!skip_until && !hid_n) lay_text(L, s + i, j - i);
                i = j;
                continue;
            }
            if (i + 3 < n && !strncmp(s + i, "<!--", 4)) {
                const char *e = strstr(s + i + 4, "-->");
                i = e ? (int)(e - s) + 3 : n;
                continue;
            }
            int j = i + 1;
            bool closing = j < n && s[j] == '/';
            if (closing) j++;
            if (j >= n || !(isalpha((unsigned char)s[j]) || s[j] == '!' || s[j] == '?')) { if (!skip_until) lay_char(L, '<'); i++; continue; }
            int k = j;
            char q = 0;
            while (k < n && (q || s[k] != '>')) {
                if (q) { if (s[k] == q) q = 0; }
                else if (s[k] == '"' || s[k] == '\'') q = s[k];
                k++;
                if (k - j > 4000) break;
            }
            int nl = 0;
            while (j + nl < k && isalnum((unsigned char)s[j + nl])) nl++;
            if (skip_until) {
                if (closing && tag_is(s + j, nl, skip_until)) skip_until = NULL;
            } else if (!closing && tag_in(s + j, nl, "script style svg select template iframe noscript head-skip object canvas video audio")) {
                static const char *const names[] = {"script", "style", "svg", "select", "template", "iframe", "noscript", "object", "canvas", "video", "audio"};
                for (int t = 0; t < 11; t++) if (tag_is(s + j, nl, names[t])) skip_until = names[t];
                if (k > j && s[k - 1] == '/') skip_until = NULL;   // self-closed
            } else if (hid_n) {
                if (nl == hid_n && !strncasecmp(s + j, hid, nl)) {
                    bool selfc = k > j && s[k - 1] == '/';
                    if (closing) { if (--hid_d <= 0) hid_n = 0; }
                    else if (hid_soft) { hid_n = 0; continue; }       // unclosed <p>/<li>: this tag ends it; parse it again
                    else if (!selfc) hid_d++;
                }
            } else if (L->sh && L->sh->nhide && !closing && hide_start(L->sh, s + j, k - j, nl, hid, &hid_n, &hid_soft)) {
                hid_d = 1;
            } else {
                lay_tag(L, s + j, k - j, closing);
            }
            i = k < n ? k + 1 : n;
        }
    }
    lay_flush_word(L);
    lay_newline(L, false);
    b->doc_h = L->y + MARGIN;
    free(L);
}

// ================================================================ view

static int view_h(browser_t *b) { return b->view->r.h - 4; }
static int view_w(browser_t *b) { return b->view->r.w - 4 - SCROLL_W; }

static void br_clamp(browser_t *b)
{
    int max = b->doc_h - view_h(b);
    if (b->scroll > max) b->scroll = max;
    if (b->scroll < 0) b->scroll = 0;
}

// ================================================================ thumbnails

// Every <img> of a page whose picture is a PNG or JPEG gets a box in the layout (the size its tag announces, or 100 x 100).
// A worker task then fetches the pictures one after the other and decodes each to fit 100 x 100 (a JPEG is decoded
// directly at 1/8, 1/4 or 1/2 of its size, so a big photo costs little memory); the page is laid out again, a few times a
// second at most, as thumbnails arrive. A click on a thumbnail opens it enlarged (img_preview.c).
typedef struct { int epoch, n; char *url[TH_MAX]; } thload_t;
typedef struct { int epoch, idx, rc, w, h; uint8_t *px; } thres_t;

static int s_th_epoch;                           // bumped when the pictures of the page change: older work is dropped
static volatile bool s_th_cancel, s_th_running;

static void thumbs_cancel(void) { s_th_epoch++; s_th_cancel = true; }

static void thumbs_free(browser_t *b)
{
    thumbs_cancel();
    for (int i = 0; i < TH_MAX; i++) { free(b->th[i].px); free(b->th[i].url); }
    memset(b->th, 0, sizeof(b->th));
    b->nth = 0; b->th_dirty = false; b->th_busy = false; b->th_done = b->th_total = 0;
}

// Where to load a picture from: in Wayback mode from the archive, as it was archived (the "im_" form).
static void th_fetch_url(const browser_t *b, const char *url, char *out, int n)
{
    if (b->wb && (!strncasecmp(url, "http://", 7) || !strncasecmp(url, "https://", 8)))
        snprintf(out, n, "https://web.archive.org/web/%sim_/%s", b->wb_ts[0] ? b->wb_ts : b->wb_date, url);
    else strlcpy(out, url, n);
}

static void thumbs_reflow(browser_t *b)
{
    b->th_dirty = false;
    b->th_reflow = os_uptime_ms();
    if (!b->src || b->img) return;
    int keep = b->scroll, fl = b->focus_link;
    page_layout(b, view_w(b));
    b->scroll = keep;
    b->focus_link = fl < b->nlinks ? fl : -1;       // links are numbered the same way whatever the state of a thumbnail
    br_clamp(b);
    ui_invalidate(b->view);
}

static void thumb_done(void *arg)
{
    thres_t *r = arg;
    browser_t *b = s_br;
    if (!b || r->epoch != s_th_epoch || r->idx < 0 || r->idx >= TH_MAX) { if (r) { free(r->px); free(r); } return; }
    thumb_t *t = &b->th[r->idx];
    free(t->px);
    t->px = NULL;
    if (r->rc == 0) { t->px = r->px; t->w = (uint8_t)r->w; t->h = (uint8_t)r->h; t->state = TH_READY; }
    else { free(r->px); t->state = TH_FAIL; }
    b->th_done++;
    b->th_dirty = true;
    free(r);
}

static void thumbs_finished(void *arg)
{
    browser_t *b = s_br;
    if (!b || (int)(intptr_t)arg != s_th_epoch) return;
    b->th_busy = false;
    for (int i = 0; i < b->nth; i++) if (b->th[i].state == TH_NONE && b->th[i].url) b->th[i].state = TH_FAIL;   // never answered
    thumbs_reflow(b);
    br_show_link(b);
}

static void thumb_task(void *arg)
{
    thload_t *J = arg;
    while (s_th_running && J->epoch == s_th_epoch) vTaskDelay(pdMS_TO_TICKS(20));        // the previous batch aborts first
    if (J->epoch == s_th_epoch) {
        s_th_running = true;
        s_th_cancel = false;
        for (int i = 0; i < J->n && J->epoch == s_th_epoch && !s_th_cancel; i++) {
            if (!J->url[i]) continue;
            thres_t *r = calloc(1, sizeof(thres_t));
            if (!r) break;
            r->epoch = J->epoch; r->idx = i; r->rc = -100;
            char *body = NULL;
            int len = 0, st;
            if (!strncmp(J->url[i], "file://", 7)) { body = fs_read_all(J->url[i] + 7, &len); st = body ? 200 : -2; }
            else { char ctype[48]; st = net_fetch(J->url[i], &body, &len, ctype, sizeof(ctype), NULL, 0, TH_FETCH_MAX, &s_th_cancel, NULL); }
            if (st >= 0 && st < 400 && body && len > 8) {
                img_t im;
                int rc = img_decode((uint8_t *)body, len, TH_SIZE, TH_SIZE, 0xFFFFFF, &im);
                if (rc == IMG_OK) { r->px = im.px; r->w = im.w; r->h = im.h; r->rc = 0; } else r->rc = rc;
            }
            free(body);
            if (s_th_cancel || J->epoch != s_th_epoch) { free(r->px); free(r); break; }
            ev_call(thumb_done, r);
            if (st == -1) break;                                                          // no network at all
        }
        s_th_running = false;
        ev_call(thumbs_finished, (void *)(intptr_t)J->epoch);
    }
    for (int i = 0; i < J->n; i++) free(J->url[i]);
    free(J);
    vTaskDelete(NULL);
}

static void thumbs_start(browser_t *b)
{
    if (!b->pics || b->nth == 0) return;
    thload_t *J = calloc(1, sizeof(thload_t));
    if (!J) return;
    s_th_epoch++;
    s_th_cancel = true;                                // a batch still running for an older page stops
    J->epoch = s_th_epoch;
    int total = 0;
    for (int i = 0; i < b->nth; i++) {
        if (!b->th[i].url || b->th[i].state != TH_NONE) continue;
        char u[URL_MAX];
        th_fetch_url(b, b->th[i].url, u, sizeof(u));
        J->url[i] = heap_caps_malloc(strlen(u) + 1, MALLOC_CAP_SPIRAM);
        if (J->url[i]) { strcpy(J->url[i], u); total++; }
        J->n = i + 1;
    }
    b->th_total = total; b->th_done = 0; b->th_busy = total > 0;
    if (!total || xTaskCreatePinnedToCore(thumb_task, "thumbs", 8192, J, 2, NULL, SYS_CORE) != pdPASS) {
        for (int i = 0; i < J->n; i++) free(J->url[i]);
        free(J);
        b->th_busy = false;
    }
}

static void br_nav(const char *url) { if (s_br) br_go(s_br, url, true); }

// link: the link around the thumbnail, or -1. The preview offers it as "Open link".
static void thumb_preview(browser_t *b, int idx, int link)
{
    if (idx < 0 || idx >= TH_MAX || !b->th[idx].url) return;
    const thumb_t *t = &b->th[idx];
    char fu[URL_MAX];
    th_fetch_url(b, t->url, fu, sizeof(fu));
    const char *lk = NULL;
    if (link >= 0 && link < b->nlinks && strncmp(b->links[link], "thumb:", 6) && strncmp(b->links[link], "form:", 5)) lk = b->links[link];
    img_preview_open(fu, fs_basename(t->url), t->state == TH_READY ? t->px : NULL, t->w, t->h, t->url, lk, br_nav);
}

static int first_box_at(browser_t *b, int y)
{
    int lo = 0, hi = b->nbox;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (b->boxes[mid].y + TH_SIZE + 4 < y) lo = mid + 1; else hi = mid;   // a thumbnail is 100 high
    }
    return lo;
}

static void big_text(gfx_t *g, int x, int y, const char *s, int n, uint8_t col)
{
    for (int i = 0; i < n; ) {
        int b;
        int gi = gfx_glyph(s, i, n, &b);
        for (int r = 0; r < FONT_UI_H; r++) {
            uint32_t bits = font_ui_rows[gi][r];
            bits |= bits >> 1;
            for (int k = 0; bits; k++, bits = (bits << 1) & 0xFFFF) if (bits & 0x8000) gfx_fill(g, x + k * 2, y + r * 2, 2, 2, col);
        }
        x += (font_ui_adv[gi] + 1) * 2;
        i += b;
    }
}

static void view_paint(widget_t *w, gfx_t *g)
{
    browser_t *b = w->win->user;
    uint8_t pbg = (b->style_on && (b->sheet.t[BT_PAGE].set & BC_BG)) ? b->sheet.t[BT_PAGE].bg : C_WHITE;
    gfx_fill(g, 0, 0, w->r.w, w->r.h, pbg);
    ui_draw_sunken(g, 0, 0, w->r.w, w->r.h);
    b->sb.total = b->doc_h; b->sb.page = view_h(b); b->sb.pos = b->scroll;
    rect_t sr = {w->r.w - 2 - SCROLL_W, 2, SCROLL_W, w->r.h - 4};
    scroll_paint(g, &sr, &b->sb, false);
    gfx_state_t st;
    gfx_save(g, &st);
    if (!gfx_clip(g, 2, 2, view_w(b), view_h(b))) { gfx_restore(g, &st); return; }
    int top = b->scroll, bottom = b->scroll + view_h(b);
    if (b->img) {
        int ry0 = top - MARGIN < 0 ? 0 : top - MARGIN, ry1 = bottom - MARGIN > b->img_h ? b->img_h : bottom - MARGIN;
        int x0 = 2 + (view_w(b) > b->img_w ? (view_w(b) - b->img_w) / 2 : 0);
        if (ry1 > ry0) gfx_blit(g, x0, 2 + MARGIN + ry0 - top, b->img_w, ry1 - ry0, b->img + (size_t)ry0 * b->img_w, b->img_w);
        gfx_restore(g, &st);
        return;
    }
    bool foc = ui_focused(w);
    for (int i = first_box_at(b, top); i < b->nbox; i++) {
        box_t *x = &b->boxes[i];
        if (x->y > bottom + TH_SIZE) break;           // boxes of a line are not in order of y (a thumbnail is tall)
        int px = 2 + x->x, py = 2 + x->y - top;
        if (!gfx_visible(g, px, py, x->w, x->h)) continue;
        if (x->style & ST_HR) { gfx_hline(g, px, py + 3, x->w, C_DKGREY); gfx_hline(g, px, py + 4, x->w, C_GREY); continue; }
        bool sel = x->link >= 0 && x->link == b->focus_link;
        if (x->style & ST_THUMB) {
            const thumb_t *t = x->aux < TH_MAX ? &b->th[x->aux] : NULL;
            if (t && t->state == TH_READY && t->px) gfx_blit(g, px + (x->w - t->w) / 2, py + (x->h - t->h) / 2, t->w, t->h, t->px, t->w);
            else { gfx_fill(g, px, py, x->w, x->h, C_GREY); gfx_frame(g, px, py, x->w, x->h, C_DKGREY); }
            if (x->link >= 0 && x->link == b->focus_link) gfx_dotted(g, px - 1, py - 1, x->w + 2, x->h + 2, foc ? C_BLACK : C_DKGREY);
            continue;
        }
        if (x->style & ST_FIELD) {
            gfx_fill(g, px, py, x->w, x->h, C_WHITE);
            ui_draw_sunken(g, px, py, x->w, x->h);
            gfx_text(g, px + 4, py + 2, b->text + x->off, x->len, FONT_UI, C_DKGREY);
            if (sel) gfx_dotted(g, px - 1, py - 1, x->w + 2, x->h + 2, foc ? C_BLACK : C_DKGREY);
            continue;
        }
        if (x->bg != 0xFF && !sel) {
            bool first = i == 0 || b->boxes[i - 1].y != x->y;
            if (x->tag >= BT_H1 && x->tag <= BT_H3) { if (first) gfx_fill(g, 2, py - 1, view_w(b), x->h + 2, x->bg); }   // heading band
            else if (!first && b->boxes[i - 1].bg == x->bg && b->boxes[i - 1].x < x->x) {
                int fx = 2 + b->boxes[i - 1].x + b->boxes[i - 1].w;
                gfx_fill(g, fx, py, px + x->w - fx, x->h, x->bg);
            } else gfx_fill(g, px, py, x->w, x->h, x->bg);
        }
        uint8_t col = (x->style & ST_LINK) ? C_BLUE : (x->style & ST_DIM) ? C_DKGREY : C_BLACK;
        if (x->fg != 0xFF) col = x->fg;
        // words of one link on one line are joined: the gap gets the underline / highlight too
        int gap = 0;
        if (i > 0 && x->link >= 0 && b->boxes[i - 1].link == x->link && b->boxes[i - 1].y + b->boxes[i - 1].h == x->y + x->h &&
            b->boxes[i - 1].x < x->x) gap = x->x - (b->boxes[i - 1].x + b->boxes[i - 1].w);
        if (sel) { gfx_fill(g, px - 1 - gap, py, x->w + 2 + gap, x->h, foc ? C_NAVY : C_DKGREY); col = C_WHITE; }
        if (gap && (x->style & ST_LINK) && !(x->style & ST_BIG)) gfx_hline(g, px - gap, py + (x->style & ST_MONO ? 14 : 12), gap, col);
        const char *t = b->text + x->off;
        if (x->style & ST_BIG) big_text(g, px, py + 2, t, x->len, col);
        else gfx_text(g, px, py + (x->style & ST_MONO ? 0 : 1), t, x->len, style_font(x->style), col);
        if ((x->style & ST_LINK) && !(x->style & ST_BIG)) gfx_hline(g, px, py + (x->style & ST_MONO ? 14 : 12), x->w, col);
        if (b->edit && i == b->sel_box) gfx_dotted(g, px - 1, py - 1, x->w + 2, x->h + 2, C_RED);
    }
    gfx_restore(g, &st);
}

static void br_set_status(browser_t *b, const char *s) { ui_set_text(b->status, s); }

static void br_show_link(browser_t *b)
{
    if (b->edit) { st_status(b); return; }
    if (b->focus_link >= 0 && b->focus_link < b->nlinks) {
        const char *u = b->links[b->focus_link];
        if (!strncmp(u, "thumb:", 6)) {
            int i = atoi(u + 6);
            char st[URL_MAX + 24];
            snprintf(st, sizeof(st), "Click to enlarge: %s", i >= 0 && i < TH_MAX && b->th[i].url ? b->th[i].url : "");
            br_set_status(b, st);
        } else br_set_status(b, !strncmp(u, "form:", 5) ? "Search box: press Enter to type" : u);
    } else if (b->img && !b->loading) {
        br_set_status(b, b->img_info);
    } else if (b->wb && !b->loading && b->wb_ts[0]) {
        char a[24], c[24], t[96];
        wb_fmt(b->wb_ts, a, sizeof(a)); wb_fmt(b->wb_date, c, sizeof(c));
        snprintf(t, sizeof(t), "Archived copy of %s (you asked for %s)", a, c);
        br_set_status(b, t);
    } else br_set_status(b, b->loading ? "Loading..." : "Done");
}

static void br_focus_link(browser_t *b, int link)
{
    b->focus_link = link;
    if (link >= 0) {
        for (int i = 0; i < b->nbox; i++) {
            if (b->boxes[i].link != link) continue;
            if (b->boxes[i].y < b->scroll + 4) b->scroll = b->boxes[i].y - 20;
            if (b->boxes[i].y + b->boxes[i].h > b->scroll + view_h(b) - 4) b->scroll = b->boxes[i].y - view_h(b) / 2;
            br_clamp(b);
            break;
        }
    }
    br_show_link(b);
    ui_invalidate(b->view);
}

static void br_follow(browser_t *b, int link)
{
    if (link < 0 || link >= b->nlinks) return;
    const char *u = b->links[link];
    if (!strncmp(u, "thumb:", 6)) { thumb_preview(b, atoi(u + 6), -1); return; }
    if (!strncmp(u, "form:", 5)) {
        char q[96] = "", eq[200], url[URL_MAX];
        if (!inputbox(b->win, "Search", "Text to send:", q, sizeof(q)) || !q[0]) return;
        url_encode(q, eq, sizeof(eq));
        snprintf(url, sizeof(url), "%s%s", u + 5, eq);
        br_go(b, url, true);
        return;
    }
    char url[URL_MAX];
    strlcpy(url, u, sizeof(url));
    br_go(b, url, true);
}

// first link whose first box is at or below the top of the view (for Tab from nothing)
static int first_visible_link(browser_t *b, bool backwards)
{
    int best = -1;
    for (int i = 0; i < b->nbox; i++) {
        box_t *x = &b->boxes[i];
        if (x->link < 0) continue;
        bool vis = x->y + x->h > b->scroll && x->y < b->scroll + view_h(b);
        if (!vis) continue;
        if (!backwards) return x->link;
        best = x->link;
    }
    return best;
}

static bool view_key(widget_t *w, const event_t *e)
{
    browser_t *b = w->win->user;
    if (!e->down || (e->mods & (MOD_ALT | MOD_CTRL))) return false;
    int page = view_h(b) - 30;
    switch (e->key) {
    case K_UP: b->scroll -= 30; break;
    case K_DOWN: b->scroll += 30; break;
    case K_PGUP: b->scroll -= page; break;
    case K_PGDN: b->scroll += page; break;
    case K_SPACE: b->scroll += (e->mods & MOD_SHIFT) ? -page : page; break;
    case K_HOME: b->scroll = 0; break;
    case K_END: b->scroll = b->doc_h; break;
    case K_TAB: {
        if (!b->nlinks) return true;
        bool back = e->mods & MOD_SHIFT;
        int vis_first = first_visible_link(b, false), vis_last = first_visible_link(b, true);
        int n = b->focus_link;
        bool focus_visible = n >= 0 && vis_first >= 0 && n >= vis_first && n <= vis_last;
        if (!focus_visible && vis_first >= 0) n = back ? vis_last : vis_first;
        else if (n < 0) n = back ? b->nlinks - 1 : 0;
        else n = (n + (back ? b->nlinks - 1 : 1)) % b->nlinks;
        br_focus_link(b, n);
        return true;
    }
    case K_ENTER: case K_KP_ENTER: if (!b->edit) br_follow(b, b->focus_link); return true;
    default: return false;
    }
    br_clamp(b);
    ui_invalidate(w);
    return true;
}

static void view_mouse(widget_t *w, int type, int x, int y, int btn, int clicks)
{
    browser_t *b = w->win->user;
    rect_t sr = {w->r.w - 2 - SCROLL_W, 2, SCROLL_W, w->r.h - 4};
    if (type == EV_WHEEL) { b->scroll -= btn * 45; br_clamp(b); ui_invalidate(w); return; }
    if (b->sb_drag || (type == EV_MOUSE_DOWN && btn == BTN_LEFT && rect_has(&sr, x, y))) {
        if (type == EV_MOUSE_DOWN) b->sb_drag = true;
        b->sb.total = b->doc_h; b->sb.page = view_h(b); b->sb.pos = b->scroll;
        if (scroll_mouse(&b->sb, &sr, false, type, x, y, 30)) { b->scroll = b->sb.pos; br_clamp(b); ui_invalidate(w); }
        if (type == EV_MOUSE_UP) { b->sb_drag = false; ui_invalidate(w); }
        return;
    }
    if (type != EV_MOUSE_DOWN && type != EV_MOUSE_MOVE) return;
    int dy = y - 2 + b->scroll, dx = x - 2;
    if (b->edit) { if (type == EV_MOUSE_DOWN && btn == BTN_LEFT) st_pick(b, dx, dy); return; }
    int hit = -1, thumb_box = -1;
    for (int i = first_box_at(b, dy - TH_SIZE - 4); i < b->nbox; i++) {
        box_t *bx = &b->boxes[i];
        if (bx->y > dy + TH_SIZE + 4) break;
        bool inside = dx >= bx->x && dx < bx->x + bx->w && dy >= bx->y && dy < bx->y + bx->h;
        if (inside && (bx->style & ST_THUMB)) thumb_box = i;
        if (bx->link >= 0 && inside) hit = bx->link;
    }
    if (type == EV_MOUSE_MOVE) {
        if (btn == 0 && hit != b->focus_link && hit >= 0) { b->focus_link = hit; br_show_link(b); ui_invalidate(w); }
        return;
    }
    if (btn == BTN_LEFT && thumb_box >= 0) {
        // a click enlarges the thumbnail; Ctrl or Shift + click follows the link around it, if there is one
        int lk = b->boxes[thumb_box].link, idx = b->boxes[thumb_box].aux;
        bool real = lk >= 0 && lk < b->nlinks && strncmp(b->links[lk], "thumb:", 6) != 0;
        b->focus_link = lk;
        if (real && (input_mods() & (MOD_CTRL | MOD_SHIFT))) br_follow(b, lk);
        else { thumb_preview(b, idx, lk); ui_invalidate(w); }
        return;
    }
    if (btn == BTN_LEFT && hit >= 0) { b->focus_link = hit; br_follow(b, hit); }
}
static const canvas_ops_t view_ops = {view_paint, view_key, view_mouse};

// ================================================================ loading

static const char s_home[] =
    "<title>Home</title><h1>Bevel Browser</h1>"
    "<p>A small web browser for a small computer. It shows text, headings, lists and links. It does not run scripts or "
    "web style sheets; pages are styled by small .bevelcss files you make yourself.</p>"
    "<h3>Places that work well</h3><ul>"
    "<li><a href=\"http://frogfind.com/\">FrogFind</a> - search the web; results and pages are simplified for old computers</li>"
    "<li><a href=\"https://text.npr.org/\">NPR text edition</a> - news as plain text</li>"
    "<li><a href=\"https://lite.cnn.com/\">CNN Lite</a> - news headlines</li>"
    "<li><a href=\"http://wttr.in/?0AT\">wttr.in</a> - the weather as text</li>"
    "<li><a href=\"https://en.m.wikipedia.org/wiki/Special:Random\">Wikipedia</a> - a random article</li>"
    "<li><a href=\"http://info.cern.ch/hypertext/WWW/TheProject.html\">The first web page</a> - CERN, 1991</li>"
    "<li><a href=\"http://example.com/\">example.com</a> - the simplest test page</li></ul>"
    "<h3>On this computer</h3><ul>"
    "<li><a href=\"file:///disk/Documents/Welcome.txt\">Welcome.txt</a> on the drive</li></ul>"
    "<h3>Keys</h3><ul>"
    "<li><b>Tab</b> / <b>Shift+Tab</b>: next / previous link. <b>Enter</b>: follow it</li>"
    "<li><b>Arrows</b>, <b>PgUp</b>, <b>PgDn</b>, <b>Space</b>: scroll</li>"
    "<li><b>Ctrl+L</b> or <b>F6</b>: type an address, or words to search for</li>"
    "<li><b>Backspace</b> or <b>Alt+Left</b>: back. <b>Alt+Right</b>: forward. <b>Alt+Home</b>: this page</li>"
    "<li><b>F5</b>: reload. <b>Esc</b>: stop loading</li>"
    "<li><b>Ctrl+E</b>: style edit mode (Style menu): colours, rules, hide blocks, save as .bevelcss</li></ul>"
    "<hr><p>Network: open <b>Network</b> in the Bevel menu to join a Wi-Fi network.</p>";

static const char s_home_wb[] =
    "<title>Wayback</title><h1>Wayback Machine</h1>"
    "<p>Every address you open is looked up in the Internet Archive: the page shown is the capture closest to the "
    "date you chose.</p><ul>"
    "<li><b>Date</b> button or <b>Ctrl+D</b>: choose another date (2005-06-15, 15.06.2005 or just 2005)</li>"
    "<li><b>Ctrl+L</b> or <b>F6</b>: type an address (for example <code>yahoo.com</code>)</li>"
    "<li>Links in a page open the capture closest to the same date</li>"
    "<li><b>Back</b>, <b>Forward</b>, <b>Reload</b> and <b>Esc</b> work as in the Browser</li></ul>"
    "<h3>To save memory</h3><p>Pages are simplified: no images, scripts, style sheets, frames or hidden header data, "
    "and a very long page is cut. Archive lookups can be slow: wait for the page to load.</p>"
    "<hr><p>Network: open <b>Network</b> in the Bevel menu to join a Wi-Fi network.</p>";

static void br_set_page(browser_t *b, char *src, int len, bool plain)
{
    free(b->img); b->img = NULL;
    thumbs_free(b);
    free(b->src);
    b->src = src; b->src_len = len; b->plain = plain;
    b->scroll = 0; b->focus_link = -1; b->sel_box = -1;
    style_load(b, false);
    page_layout(b, view_w(b));
    char t[140];
    if (b->wb) { char d[24]; wb_fmt(b->wb_ts[0] ? b->wb_ts : b->wb_date, d, sizeof(d)); snprintf(t, sizeof(t), "%s - Wayback %s", b->title[0] ? b->title : b->url, d); }
    else snprintf(t, sizeof(t), "%s - Browser", b->title[0] ? b->title : b->url);
    wm_set_title(b->win, t);
    ui_textfield_set(b->url_f, b->url);
    ui_invalidate(b->view);
    thumbs_start(b);
}

static void br_error_page(browser_t *b, const char *msg)
{
    char *h = heap_caps_malloc(600 + strlen(b->url), MALLOC_CAP_SPIRAM);
    if (!h) return;
    int n = sprintf(h, "<title>Problem loading page</title><h2>The page could not be shown</h2><p>%s</p><p><code>%s</code></p>"
                       "<p><a href=\"about:home\">Go to the home page</a></p>", msg, b->url);
    br_set_page(b, h, n, false);
}

// A PNG or JPEG picture instead of a page: reduced to the width of the window, then shown like a page that scrolls.
static void br_show_image(browser_t *b, char *body, int len)
{
    int mw = view_w(b) - 2 * MARGIN;
    if (mw < 64) mw = 64;
    int mh = 2500000 / mw;          // keeps the decoded picture under ~2.5 MB
    if (mh > 4000) mh = 4000;
    img_t im;
    thumbs_free(b);
    int r = img_decode((uint8_t *)body, len, mw, mh, 0xFFFFFF, &im);
    free(body);
    if (r != IMG_OK) { br_error_page(b, img_error_text(r)); return; }
    free(b->img);
    free(b->src); b->src = NULL; b->src_len = 0;
    page_free_layout(b);
    b->img = im.px; b->img_w = im.w; b->img_h = im.h;
    b->doc_h = im.h + 2 * MARGIN;
    b->scroll = 0; b->focus_link = -1; b->laid_w = view_w(b);
    snprintf(b->title, sizeof(b->title), "%s", fs_basename(b->url));
    if (im.w != im.src_w) snprintf(b->img_info, sizeof(b->img_info), "Picture %d x %d, shown at %d x %d%s", im.src_w, im.src_h, im.w, im.h, im.truncated ? " (file incomplete)" : "");
    else snprintf(b->img_info, sizeof(b->img_info), "Picture %d x %d%s", im.src_w, im.src_h, im.truncated ? " (file incomplete)" : "");
    char t[140];
    snprintf(t, sizeof(t), "%s - %s", b->title, b->wb ? "Wayback" : "Browser");
    wm_set_title(b->win, t);
    ui_textfield_set(b->url_f, b->url);
    ui_invalidate(b->view);
}

typedef struct { int gen; char url[URL_MAX], final_url[URL_MAX], ctype[64]; char *body; int len, status;
                 bool wb; char wb_date[9], wb_ts[15]; } load_t;

static void br_update_buttons(browser_t *b)
{
    ui_enable(b->b_back, b->hpos > 0);
    ui_enable(b->b_fwd, b->hpos < b->hlen - 1);
    ui_set_text(b->b_reload, b->loading ? "Stop" : "&Reload");
}

static void load_done(void *arg)
{
    load_t *l = arg;
    browser_t *b = s_br;
    if (!b || l->gen != b->gen) { free(l->body); free(l); return; }
    b->loading = false;
    wm_busy(false);
    if (l->status < 0) {
        if (l->status != -4) br_error_page(b, net_error_text(l->status));
    } else {
        if (l->final_url[0] && strcmp(l->final_url, b->url)) {
            strlcpy(b->url, l->final_url, sizeof(b->url));
            free(b->hist[b->hpos]);
            b->hist[b->hpos] = strdup(b->url);
        }
        if (l->wb) strlcpy(b->wb_ts, l->wb_ts, sizeof(b->wb_ts));
        if (l->status < 400 && l->body && l->len > 8 && img_is_image((uint8_t *)l->body, l->len)) {
            br_show_image(b, l->body, l->len);
            l->body = NULL;
            free(l);
            br_update_buttons(b);
            br_show_link(b);
            return;
        }
        bool is_text = !strncasecmp(l->ctype, "text/plain", 10);
        bool is_html = !l->ctype[0] || !strncasecmp(l->ctype, "text/html", 9) || !strncasecmp(l->ctype, "application/xhtml", 17);
        if (is_text || is_html) {
            if (l->wb && l->status >= 400) {
                char m[160];
                if (l->status == 404) snprintf(m, sizeof(m), "The Wayback Machine has no copy of this address.");
                else snprintf(m, sizeof(m), "The Wayback Machine answered with error %d. Try again in a moment.", l->status);
                br_error_page(b, m);
            } else if (l->status >= 400 && l->len < 20) {
                char m[80];
                snprintf(m, sizeof(m), "The server answered with error %d.", l->status);
                br_error_page(b, m);
            } else {
                if (l->wb && is_html && l->len > 0) {
                    int n2 = 0;
                    char *simple = wb_simplify(l->body, l->len, l->len > WB_FETCH_MAX - 6000, &n2);
                    if (simple) { free(l->body); l->body = simple; l->len = n2; }
                }
                br_set_page(b, l->body, l->len, is_text); l->body = NULL;
            }
        } else {
            char m[200];
            if (!strncasecmp(l->ctype, "image/", 6)) snprintf(m, sizeof(m), "%s (this one is \"%.40s\", %d KB).", img_error_text(IMG_E_FORMAT), l->ctype, l->len / 1024);
            else snprintf(m, sizeof(m), "This is not a text page (it is \"%.60s\", %d KB). The browser shows text pages and PNG or JPEG pictures only.", l->ctype, l->len / 1024);
            br_error_page(b, m);
        }
    }
    free(l->body);
    free(l);
    br_update_buttons(b);
    br_show_link(b);
}

static void load_task(void *arg)
{
    load_t *l = arg;
    browser_t *b = s_br;
    // wait a little for Wi-Fi if it is still connecting (just after power-on)
    for (int i = 0; i < 80; i++) {
        net_status_t st;
        net_status(&st);
        if (st.state != NET_CONNECTING || (b && b->cancel)) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (l->wb && (!strncasecmp(l->url, "http://", 7) || !strncasecmp(l->url, "https://", 8))) {
        // Wayback: find the capture closest to the wanted date. If the lookup fails, ask the Archive for the
        // wanted date directly: it redirects to the closest capture by itself. "id_" gives the page as it was
        // archived, without the Wayback toolbar and without rewritten links.
        char ts[15] = "";
        wb_closest(l->url, l->wb_date, ts, b ? &b->cancel : NULL);
        char *snap = malloc(URL_MAX + 64);
        if (!snap) l->status = -5;
        else {
            snprintf(snap, URL_MAX + 64, "https://web.archive.org/web/%sid_/%s", ts[0] ? ts : l->wb_date, l->url);
            l->status = net_fetch_soft(snap, &l->body, &l->len, l->ctype, sizeof(l->ctype), l->final_url, sizeof(l->final_url),
                                       WB_FETCH_MAX, b ? &b->cancel : NULL, b ? &b->progress : NULL);
            free(snap);
        }
        // which capture answered, and what is the address behind it
        char orig[URL_MAX];
        strlcpy(orig, l->url, sizeof(orig));
        const char *f = strstr(l->final_url, "/web/");
        if (f) {
            f += 5;
            int d = 0;
            while (isdigit((unsigned char)f[d]) && d < 14) d++;
            if (d == 14) { memcpy(l->wb_ts, f, 14); l->wb_ts[14] = 0; }
            f += d;
            if (f[0] && f[1] == 'd' && f[2] == '_') f += 3;         // "id_"
            if (*f == '/') f++;
            if (strstr(f, "://")) strlcpy(orig, f, sizeof(orig));
        }
        strlcpy(l->final_url, orig, sizeof(l->final_url));
    } else
    l->status = net_fetch(l->url, &l->body, &l->len, l->ctype, sizeof(l->ctype), l->final_url, sizeof(l->final_url), MAX_PAGE,
                          b ? &b->cancel : NULL, b ? &b->progress : NULL);
    ev_call(load_done, l);
    vTaskDelete(NULL);
}

static void br_go(browser_t *b, const char *url_in, bool push)
{
    char url[URL_MAX];
    while (*url_in == ' ') url_in++;
    if (!*url_in) return;
    if (strstr(url_in, "://") || !strncmp(url_in, "about:", 6) || !strncmp(url_in, "file:", 5)) strlcpy(url, url_in, sizeof(url));
    else if (url_in[0] == '/') snprintf(url, sizeof(url), "file://%s", url_in);
    else if (strchr(url_in, ' ') || !strchr(url_in, '.')) {
        // not an address: search for it
        char q[300];
        url_encode(url_in, q, sizeof(q));
        snprintf(url, sizeof(url), "http://frogfind.com/?q=%s", q);
    } else snprintf(url, sizeof(url), "http://%s", url_in);
    for (char *c = url; *c; c++) if (*c == ' ') *c = '+';

    if (b->dirty) {         // unsaved style edits are about to be lost
        char nh[64];
        if (!host_of(url, nh, sizeof(nh)) || strcmp(nh, b->style_host)) {
            int r = msgbox(b->win, "Style", "The style of this site has unsaved changes.\nSave it before leaving?", MB_ASK, MB_YESNOCANCEL);
            if (r == ID_CANCEL) return;
            if (r == ID_YES) st_save(b);
            b->dirty = false;
        }
    }
    b->cancel = true;       // any load in flight is abandoned
    thumbs_cancel();
    b->th_busy = false;
    b->gen++;
    b->wb_ts[0] = 0;
    if (b->loading) { b->loading = false; wm_busy(false); }
    strlcpy(b->url, url, sizeof(b->url));
    if (push) {
        for (int i = b->hpos + 1; i < b->hlen; i++) { free(b->hist[i]); b->hist[i] = NULL; }
        if (b->hlen && b->hpos == HIST_MAX - 1) { free(b->hist[0]); memmove(b->hist, b->hist + 1, (HIST_MAX - 1) * sizeof(char *)); b->hpos--; }
        b->hpos = b->hlen ? b->hpos + 1 : 0;
        b->hist[b->hpos] = strdup(url);
        b->hlen = b->hpos + 1;
    }
    ui_textfield_set(b->url_f, url);
    ui_focus(b->view);

    if (!strncmp(url, "about:", 6)) {
        const char *hp = b->wb ? s_home_wb : s_home;
        int hn = b->wb ? (int)sizeof(s_home_wb) : (int)sizeof(s_home);
        char *h = heap_caps_malloc(hn, MALLOC_CAP_SPIRAM);
        if (h) { memcpy(h, hp, hn); br_set_page(b, h, hn - 1, false); }
    } else if (!strncmp(url, "file://", 7)) {
        int n = 0;
        char *body = fs_read_all(url + 7, &n);
        if (!body) br_error_page(b, "There is no such file on the drive.");
        else if (n > 8 && img_is_image((uint8_t *)body, n)) br_show_image(b, body, n);
        else {
            const char *ext = fs_ext(url);
            br_set_page(b, body, n, !(!strcasecmp(ext, "htm") || !strcasecmp(ext, "html")));
        }
    } else {
        load_t *l = calloc(1, sizeof(load_t));
        if (!l) return;
        net_status_t st;
        net_status(&st);
        if (st.state == NET_OFF || st.state == NET_IDLE || st.state == NET_FAILED) {
            free(l);
            br_error_page(b, net_error_text(-1));
        } else {
            l->gen = b->gen;
            l->wb = b->wb;
            memcpy(l->wb_date, b->wb_date, sizeof(l->wb_date));
            strlcpy(l->url, url, sizeof(l->url));
            b->cancel = false; b->progress = 0; b->loading = true;
            wm_busy(true);
            if (xTaskCreatePinnedToCore(load_task, "fetch", 8192, l, 3, NULL, SYS_CORE) != pdPASS) {
                free(l); b->loading = false; wm_busy(false);
                br_error_page(b, net_error_text(-5));
            }
        }
    }
    br_update_buttons(b);
    br_show_link(b);
}

static void br_stop(browser_t *b)
{
    if (b->th_busy) {                                  // pictures still coming: stop them, the boxes become [text]
        thumbs_cancel();
        b->th_busy = false;
        for (int i = 0; i < b->nth; i++) if (b->th[i].state == TH_NONE && b->th[i].url) b->th[i].state = TH_FAIL;
        thumbs_reflow(b);
        if (!b->loading) { br_set_status(b, "Stopped"); return; }
    }
    if (!b->loading) return;
    b->cancel = true; b->gen++; b->loading = false;
    wm_busy(false);
    br_update_buttons(b);
    br_set_status(b, "Stopped");
}

static void br_back(browser_t *b) { if (b->hpos > 0) { b->hpos--; br_go(b, b->hist[b->hpos], false); } }
static void br_forward(browser_t *b) { if (b->hpos < b->hlen - 1) { b->hpos++; br_go(b, b->hist[b->hpos], false); } }
static void br_reload(browser_t *b) { if (b->loading) br_stop(b); else { char u[URL_MAX]; strlcpy(u, b->url, sizeof(u)); br_go(b, u, false); } }

// ================================================================ .bevelcss: loading, saving, edit mode

static bool host_of(const char *url, char *host, int n)
{
    const char *p;
    if (!strncasecmp(url, "http://", 7)) p = url + 7; else if (!strncasecmp(url, "https://", 8)) p = url + 8; else return false;
    int i = 0;
    while (*p && *p != '/' && *p != '?' && *p != '#' && *p != ':' && i < n - 1) host[i++] = tolower((unsigned char)*p++);
    host[i] = 0;
    return i > 0;
}

static const char *path_of(const char *url)
{
    const char *p = strstr(url, "://");
    const char *s = p ? strchr(p + 3, '/') : NULL;
    return s ? s : "/";
}

// Read the style file of this site: <host>.bevelcss, then each parent domain down to two labels
// (en.m.wikipedia.org -> m.wikipedia.org -> wikipedia.org), else a shipped preset. The sheet is then
// resolved for the path of the current URL.
static void style_load(browser_t *b, bool force)
{
    char host[64];
    if (!host_of(b->url, host, sizeof(host))) { memset(&b->sheet, 0, sizeof(b->sheet)); return; }    // about:, file:
    if (!b->doc) b->doc = heap_caps_calloc(1, sizeof(bc_doc_t), MALLOC_CAP_SPIRAM);
    if (!b->doc) { memset(&b->sheet, 0, sizeof(b->sheet)); return; }
    if (force || strcmp(host, b->style_host)) {
        strlcpy(b->style_host, host, sizeof(b->style_host));
        b->doc->n = 0; b->style_name[0] = 0; b->dirty = false;
        for (const char *h = host;;) {
            char path[128];
            snprintf(path, sizeof(path), STYLE_DIR "/%s.bevelcss", h);
            int n = 0;
            char *txt = fs_read_all(path, &n);
            const char *src = txt;
            if (!src) { src = bc_builtin(h); n = src ? (int)strlen(src) : 0; }
            if (src) { bc_parse(b->doc, src, n); strlcpy(b->style_name, h, sizeof(b->style_name)); free(txt); break; }
            const char *dot = strchr(h, '.');
            if (!dot || !strchr(dot + 1, '.')) break;
            h = dot + 1;
        }
    }
    bc_resolve(b->doc, path_of(b->url), &b->sheet);
}

static void br_restyle(browser_t *b)
{
    if (!b->src) return;
    style_load(b, false);
    int64_t frac = b->doc_h > 0 ? (int64_t)b->scroll * 1000 / b->doc_h : 0;
    b->sel_box = -1; b->focus_link = -1;
    page_layout(b, view_w(b));
    b->scroll = (int)(frac * b->doc_h / 1000);
    br_clamp(b);
    ui_invalidate(b->view);
}

static void st_status(browser_t *b)
{
    char s[128];
    snprintf(s, sizeof(s), "EDIT  element: %s   block: %s   scope: %s%s", bc_tag_name(b->sel_tag),
             b->sel_ctx > 0 && b->sel_ctx <= b->nsel ? b->sels[b->sel_ctx - 1] : "-", b->scope, b->dirty ? "   (unsaved)" : "");
    br_set_status(b, s);
}

static void st_pick(browser_t *b, int dx, int dy)
{
    b->sel_box = -1; b->sel_tag = BT_PAGE; b->sel_ctx = 0;
    for (int i = first_box_at(b, dy - 30); i < b->nbox; i++) {
        box_t *x = &b->boxes[i];
        if (x->y > dy) break;
        if (dx >= x->x && dx < x->x + x->w && dy >= x->y && dy < x->y + x->h) {
            b->sel_box = i; b->sel_tag = x->tag == BT_TEXT ? BT_PAGE : x->tag; b->sel_ctx = x->ctx;
            break;
        }
    }
    st_status(b);
    ui_invalidate(b->view);
}

static bool st_ready(browser_t *b)
{
    if (b->doc && b->style_host[0]) return true;
    msgbox(b->win, "Style", "Styles work on web pages (http / https).", MB_INFO, MB_OK);
    return false;
}

static void st_changed(browser_t *b)
{
    b->dirty = true;
    br_restyle(b);
    st_status(b);
}

static void st_edit_toggle(browser_t *b)
{
    if (!b->edit) {
        if (!st_ready(b)) return;
        b->edit = true; b->style_on = true; b->sel_tag = BT_PAGE; b->sel_ctx = 0;
    } else b->edit = false;
    br_restyle(b);
    br_show_link(b);
}

static void st_color(browser_t *b, uint8_t bit)
{
    if (!st_ready(b)) return;
    char buf[24] = "";
    if (!inputbox(b->win, bit == BC_BG ? "Background colour" : "Text colour", "RGB, 0-3 each (e.g. 332), or a name. Empty = none:", buf, sizeof(buf))) return;
    const char *sel = bc_tag_name(b->sel_tag);
    if (!buf[0]) bc_unset(b->doc, b->scope, sel, bit);
    else {
        bc_props_t p = {0};
        uint8_t c;
        if (!bc_color(buf, strlen(buf), &c)) { msgbox(b->win, "Style", "Not a colour. Use three digits 0-3 (R G B), e.g. 003, or a name like cream, navy, white.", MB_WARN, MB_OK); return; }
        p.set = bit; p.bg = p.fg = c;
        bc_set(b->doc, b->scope, sel, &p);
    }
    st_changed(b);
}

static void st_toggle(browser_t *b, uint8_t bit)
{
    if (!st_ready(b)) return;
    int t = b->sel_tag;
    if (t == BT_PAGE && (bit & (BC_LB | BC_LA))) { msgbox(b->win, "Style", "Click a heading, paragraph, link... first.", MB_INFO, MB_OK); return; }
    const bc_props_t *cur = &b->sheet.t[t];
    bool on = (cur->set & bit) && (cur->val & bit);
    bc_props_t p = {0};
    p.set = bit; p.val = on ? 0 : bit;
    bc_set(b->doc, b->scope, bc_tag_name(t), &p);
    st_changed(b);
}

static void st_gap(browser_t *b)
{
    if (!st_ready(b)) return;
    if (b->sel_tag == BT_PAGE) { msgbox(b->win, "Style", "Click a heading, paragraph, link... first.", MB_INFO, MB_OK); return; }
    char buf[8];
    snprintf(buf, sizeof(buf), "%d", (b->sheet.t[b->sel_tag].set & BC_GAP) ? b->sheet.t[b->sel_tag].gap : 0);
    if (!inputbox(b->win, "Space above", "Pixels above this element (0-60):", buf, sizeof(buf))) return;
    bc_props_t p = {0};
    p.set = BC_GAP; p.gap = atoi(buf) < 0 ? 0 : atoi(buf) > 60 ? 60 : atoi(buf);
    bc_set(b->doc, b->scope, bc_tag_name(b->sel_tag), &p);
    st_changed(b);
}

static void st_hide(browser_t *b, bool ask)
{
    if (!st_ready(b)) return;
    char sel[32] = "";
    if (b->sel_ctx > 0 && b->sel_ctx <= b->nsel) strlcpy(sel, b->sels[b->sel_ctx - 1], sizeof(sel));
    if (ask || !sel[0]) {
        if (!inputbox(b->win, "Hide", "Hide elements matching (tag, tag.class, tag#id, .class):", sel, sizeof(sel)) || !sel[0]) return;
    } else {
        char m[120];
        snprintf(m, sizeof(m), "Hide every block matching %s?\nThis whole block disappears from this site's pages.", sel);
        if (msgbox(b->win, "Hide block", m, MB_ASK, MB_YESNO) != ID_YES) return;
    }
    if (strchr(sel, ' ') || !strcasecmp(sel, "body") || !strcasecmp(sel, "html") || !strcasecmp(sel, "page")) { msgbox(b->win, "Style", "That selector is not allowed.", MB_WARN, MB_OK); return; }
    bc_props_t p = {0};
    p.set = BC_HIDE; p.val = BC_HIDE;
    bc_set(b->doc, b->scope, sel, &p);
    b->sel_ctx = 0;
    st_changed(b);
}

static void st_scope(browser_t *b)
{
    char buf[32];
    strlcpy(buf, b->scope, sizeof(buf));
    if (!inputbox(b->win, "Scope", "Pages the next edits apply to (path, * = anything), e.g. /* or /wiki/*:", buf, sizeof(buf))) return;
    if (buf[0] != '/') { msgbox(b->win, "Style", "The scope must start with /", MB_WARN, MB_OK); return; }
    strlcpy(b->scope, buf, sizeof(b->scope));
    st_status(b);
}

static void st_save(browser_t *b)
{
    if (!st_ready(b)) return;
    char name[64];
    if (b->style_name[0]) strlcpy(name, b->style_name, sizeof(name));
    else strlcpy(name, !strncmp(b->style_host, "www.", 4) ? b->style_host + 4 : b->style_host, sizeof(name));
    if (!inputbox(b->win, "Save style", "Domain this style is for (e.g. wikipedia.org):", name, sizeof(name)) || !name[0]) return;
    int hl = strlen(b->style_host), nl = strlen(name);
    bool ok = fs_valid_name(name) && nl <= hl && !strcmp(b->style_host + hl - nl, name) && (nl == hl || b->style_host[hl - nl - 1] == '.');
    if (!ok) { msgbox(b->win, "Style", "That domain does not match this site, so the style would never be used.", MB_WARN, MB_OK); return; }
    char *buf = heap_caps_malloc(16384, MALLOC_CAP_SPIRAM);
    if (!buf) return;
    int n = bc_serialize(b->doc, buf, 16384);
    char path[128];
    snprintf(path, sizeof(path), STYLE_DIR "/%s.bevelcss", name);
    mkdir(STYLE_DIR, 0777);
    FILE *f = n > 0 ? fopen(path, "wb") : NULL;
    bool done = f && fwrite(buf, 1, n, f) == (size_t)n;
    if (f) fclose(f);
    free(buf);
    if (!done) { msgbox(b->win, "Style", "The style could not be saved.", MB_ERROR, MB_OK); return; }
    strlcpy(b->style_name, name, sizeof(b->style_name));
    b->dirty = false;
    br_set_status(b, "Style saved");
}

static void st_clear(browser_t *b)
{
    if (!st_ready(b)) return;
    if (msgbox(b->win, "Style", "Forget the style of this site and go back to the default?", MB_ASK, MB_YESNO) != ID_YES) return;
    if (b->style_name[0]) { char path[128]; snprintf(path, sizeof(path), STYLE_DIR "/%s.bevelcss", b->style_name); remove(path); }
    style_load(b, true);
    br_restyle(b);
    br_show_link(b);
}

static void st_open_file(browser_t *b)
{
    if (!st_ready(b)) return;
    if (b->dirty) st_save(b);
    if (!b->style_name[0] || b->dirty) return;
    char path[128];
    snprintf(path, sizeof(path), STYLE_DIR "/%s.bevelcss", b->style_name);
    if (fs_exists(path)) app_editor(path);
}

// ================================================================ window

enum { BC_PICS = 200, BC_OPEN = 1, BC_HOME, BC_BACK, BC_FWD, BC_RELOAD, BC_STOP, BC_NETWORK, BC_CLOSE, BC_SOURCE, BC_DATE, BC_BM = 100,
       BC_ST_EDIT = 300, BC_ST_ON, BC_ST_BG, BC_ST_FG, BC_ST_BOLD, BC_ST_BIG, BC_ST_LB, BC_ST_LA, BC_ST_GAP, BC_ST_HIDE, BC_ST_HIDESEL,
       BC_ST_SCOPE, BC_ST_SAVE, BC_ST_CLEAR, BC_ST_FILE };
static const char *const s_bm_urls[] = {"http://frogfind.com/", "https://text.npr.org/", "https://lite.cnn.com/", "http://wttr.in/?0AT",
    "https://en.m.wikipedia.org/wiki/Special:Random", "http://info.cern.ch/hypertext/WWW/TheProject.html"};

static void on_back(widget_t *w, int c) { br_back(w->win->user); }
static void on_fwd(widget_t *w, int c) { br_forward(w->win->user); }
static void on_reload(widget_t *w, int c) { br_reload(w->win->user); }
static void on_home(widget_t *w, int c) { browser_t *b = w->win->user; if (b->wb) wb_change_date(b); else br_go(b, "about:home", true); }
static void on_go(widget_t *w, int c) { browser_t *b = w->win->user; char u[URL_MAX]; strlcpy(u, ui_textfield_get(b->url_f), sizeof(u)); br_go(b, u, true); }

static void br_command(window_t *w, int cmd)
{
    browser_t *b = w->user;
    switch (cmd) {
    case BC_OPEN: ui_focus(b->url_f); ui_textfield_select_all(b->url_f); break;
    case BC_HOME: br_go(b, "about:home", true); break;
    case BC_BACK: br_back(b); break;
    case BC_FWD: br_forward(b); break;
    case BC_RELOAD: br_reload(b); break;
    case BC_STOP: br_stop(b); break;
    case BC_PICS:
        b->pics = !b->pics;
        thumbs_free(b);
        if (b->src && !b->img) {
            int keep = b->scroll;
            page_layout(b, view_w(b));
            b->scroll = keep; b->focus_link = -1;
            br_clamp(b);
            thumbs_start(b);
            ui_invalidate(b->view);
        }
        br_show_link(b);
        break;
    case BC_NETWORK: app_network(NULL); break;
    case BC_CLOSE: wm_close(w); break;
    case BC_DATE: if (b->wb) wb_change_date(b); break;
    case BC_SOURCE:
        if (b->src) {
            FILE *f = fopen(DISK_ROOT "/Documents/page-source.txt", "wb");
            if (f) { fwrite(b->src, 1, b->src_len, f); fclose(f); app_editor(DISK_ROOT "/Documents/page-source.txt"); }
        }
        break;
    case BC_ST_EDIT: st_edit_toggle(b); break;
    case BC_ST_ON: b->style_on = !b->style_on; if (!b->style_on) b->edit = false; br_restyle(b); br_show_link(b); break;
    case BC_ST_BG: st_color(b, BC_BG); break;
    case BC_ST_FG: st_color(b, BC_FG); break;
    case BC_ST_BOLD: st_toggle(b, BC_BOLD); break;
    case BC_ST_BIG: st_toggle(b, BC_BIG); break;
    case BC_ST_LB: st_toggle(b, BC_LB); break;
    case BC_ST_LA: st_toggle(b, BC_LA); break;
    case BC_ST_GAP: st_gap(b); break;
    case BC_ST_HIDE: st_hide(b, false); break;
    case BC_ST_HIDESEL: st_hide(b, true); break;
    case BC_ST_SCOPE: st_scope(b); break;
    case BC_ST_SAVE: st_save(b); break;
    case BC_ST_CLEAR: st_clear(b); break;
    case BC_ST_FILE: st_open_file(b); break;
    default:
        if (cmd >= BC_BM && cmd < BC_BM + 6) br_go(b, s_bm_urls[cmd - BC_BM], true);
    }
}

static int br_menu_state(window_t *w, int cmd)
{
    browser_t *b = w->user;
    if (cmd == BC_BACK) return b->hpos > 0 ? 0 : MI_DISABLED;
    if (cmd == BC_FWD) return b->hpos < b->hlen - 1 ? 0 : MI_DISABLED;
    if (cmd == BC_STOP) return b->loading || b->th_busy ? 0 : MI_DISABLED;
    if (cmd == BC_PICS) return b->pics ? MI_CHECKED : 0;
    if (cmd == BC_ST_EDIT) return b->edit ? MI_CHECKED : 0;
    if (cmd == BC_ST_ON) return b->style_on ? MI_CHECKED : 0;
    if (cmd >= BC_ST_BG && cmd <= BC_ST_HIDESEL) return b->edit ? 0 : MI_DISABLED;
    return 0;
}

static bool br_key(window_t *w, const event_t *e)
{
    browser_t *b = w->user;
    bool ctrl = e->mods & MOD_CTRL, alt = e->mods & MOD_ALT;
    if (ctrl && !alt && e->key == K_L) { br_command(w, BC_OPEN); return true; }
    if (ctrl && !alt && e->key == K_E) { br_command(w, BC_ST_EDIT); return true; }
    if (!ctrl && !alt && e->key == K_F6) { br_command(w, BC_OPEN); return true; }
    if (ctrl && !alt && e->key == K_D && b->wb) { wb_change_date(b); return true; }
    if (!ctrl && !alt && e->key == K_F5) { br_reload(b); return true; }
    if (ctrl && !alt && e->key == K_R) { br_reload(b); return true; }
    if (alt && !ctrl && e->key == K_LEFT) { br_back(b); return true; }
    if (alt && !ctrl && e->key == K_RIGHT) { br_forward(b); return true; }
    if (alt && !ctrl && e->key == K_HOME) { br_go(b, "about:home", true); return true; }
    if (!ctrl && !alt && e->key == K_ESC) {
        if (b->loading || b->th_busy) { br_stop(b); return true; }
        if (w->focus == b->url_f) { ui_textfield_set(b->url_f, b->url); ui_focus(b->view); return true; }
        return true;    // Esc never closes the browser
    }
    if (!ctrl && !alt && e->key == K_BKSP && w->focus == b->view) { br_back(b); return true; }
    if ((e->key == K_ENTER || e->key == K_KP_ENTER) && w->focus == b->url_f) { on_go(b->url_f, 0); return true; }
    return false;
}

static void br_resize(window_t *w)
{
    browser_t *b = w->user;
    int cw = wm_client_w(w), ch = wm_client_h(w);
    ui_set_rect(b->url_f, 218, 5, cw - 218 - 6, 20);
    ui_set_rect(b->view, 2, 30, cw - 4, ch - 30 - 20);
    ui_set_rect(b->status, 6, ch - 16, cw - 12, 14);
    if (b->src && view_w(b) != b->laid_w) {
        // keep the reading position roughly where it was
        int64_t frac = b->doc_h > 0 ? (int64_t)b->scroll * 1000 / b->doc_h : 0;
        int fl = b->focus_link;
        page_layout(b, view_w(b));
        b->scroll = (int)(frac * b->doc_h / 1000);
        b->focus_link = fl < b->nlinks ? fl : -1;
    }
    br_clamp(b);
}

static void br_tick(void *arg)
{
    browser_t *b = s_br;
    if (!b) return;
    if (b->th_dirty && os_uptime_ms() - b->th_reflow >= 700) thumbs_reflow(b);       // thumbnails arrived: lay out again
    if (!b->loading) {
        if (b->th_busy && b->focus_link < 0) {
            char t[48];
            snprintf(t, sizeof(t), "Loading pictures... %d of %d", b->th_done, b->th_total);
            br_set_status(b, t);
        }
        return;
    }
    char s[64];
    if (b->progress) snprintf(s, sizeof(s), "Loading... %d KB", b->progress / 1024 + 1);
    else snprintf(s, sizeof(s), "Contacting the server...");
    br_set_status(b, s);
}

static void br_destroy(window_t *w)
{
    browser_t *b = w->user;
    b->cancel = true;
    if (b->loading) wm_busy(false);
    timer_del(b->timer);
    thumbs_free(b);
    page_free_layout(b);
    free(b->links); free(b->boxes); free(b->text); free(b->src); free(b->doc); free(b->sels); free(b->img);
    for (int i = 0; i < HIST_MAX; i++) free(b->hist[i]);
    s_br = NULL;
    free(b);
}

static const menu_item_t bm_file[] = {
    {"&Open address...\tCtrl+L", BC_OPEN, NULL, NULL, 0},
    {"&Reload\tF5", BC_RELOAD, NULL, NULL, 0},
    {"&Stop\tEsc", BC_STOP, NULL, NULL, 0},
    {"-", 0, NULL, NULL, 0},
    {"Show &pictures", BC_PICS, NULL, NULL, 0},
    {"&View page source", BC_SOURCE, NULL, &icon16_text, 0},
    {"&Network...", BC_NETWORK, NULL, &icon16_computer, 0},
    {"-", 0, NULL, NULL, 0},
    {"&Close\tAlt+F4", BC_CLOSE, NULL, NULL, 0},
    {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t bm_go[] = {
    {"&Back\tAlt+Left", BC_BACK, NULL, NULL, 0},
    {"&Forward\tAlt+Right", BC_FWD, NULL, NULL, 0},
    {"&Home\tAlt+Home", BC_HOME, NULL, NULL, 0},
    {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t bm_marks[] = {
    {"&FrogFind search", BC_BM + 0, NULL, NULL, 0},
    {"&NPR text news", BC_BM + 1, NULL, NULL, 0},
    {"&CNN Lite", BC_BM + 2, NULL, NULL, 0},
    {"&Weather (wttr.in)", BC_BM + 3, NULL, NULL, 0},
    {"Wikipedia: &random article", BC_BM + 4, NULL, NULL, 0},
    {"The f&irst web page", BC_BM + 5, NULL, NULL, 0},
    {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t bm_style[] = {
    {"&Edit mode\tCtrl+E", BC_ST_EDIT, NULL, NULL, 0},
    {"&Use site style", BC_ST_ON, NULL, NULL, 0},
    {"-", 0, NULL, NULL, 0},
    {"&Background colour...", BC_ST_BG, NULL, NULL, 0},
    {"&Text colour...", BC_ST_FG, NULL, NULL, 0},
    {"Bol&d on/off", BC_ST_BOLD, NULL, NULL, 0},
    {"Bi&g text on/off", BC_ST_BIG, NULL, NULL, 0},
    {"Line &above on/off", BC_ST_LB, NULL, NULL, 0},
    {"Line be&low on/off", BC_ST_LA, NULL, NULL, 0},
    {"&Space above...", BC_ST_GAP, NULL, NULL, 0},
    {"&Hide this block...", BC_ST_HIDE, NULL, NULL, 0},
    {"Hide selecto&r...", BC_ST_HIDESEL, NULL, NULL, 0},
    {"-", 0, NULL, NULL, 0},
    {"Sc&ope...", BC_ST_SCOPE, NULL, NULL, 0},
    {"Sa&ve style...", BC_ST_SAVE, NULL, NULL, 0},
    {"&Clear site style...", BC_ST_CLEAR, NULL, NULL, 0},
    {"Open style &file", BC_ST_FILE, NULL, &icon16_text, 0},
    {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t bm_bar[] = {{"&File", 0, bm_file, NULL, 0}, {"&Go", 0, bm_go, NULL, 0}, {"&Style", 0, bm_style, NULL, 0}, {"&Bookmarks", 0, bm_marks, NULL, 0}, {NULL, 0, NULL, NULL, 0}};
static const menu_item_t bm_wayback[] = {
    {"Change &date...\tCtrl+D", BC_DATE, NULL, NULL, 0},
    {NULL, 0, NULL, NULL, 0},
};
static const menu_item_t bm_bar_wb[] = {{"&File", 0, bm_file, NULL, 0}, {"&Go", 0, bm_go, NULL, 0}, {"&Wayback", 0, bm_wayback, NULL, 0}, {"&Style", 0, bm_style, NULL, 0}, {"&Bookmarks", 0, bm_marks, NULL, 0}, {NULL, 0, NULL, NULL, 0}};

static void wb_set_mode(browser_t *b, bool wb)
{
    b->wb = wb;
    b->win->icon = wb ? &icon16_app : &icon16_firefox;
    ui_set_text(b->b_home, wb ? "&Date" : "&Home");
    wm_set_menubar(b->win, wb ? bm_bar_wb : bm_bar);
}

// Wayback start: ask for the date, then for the address, and load it.
static void wb_start(browser_t *b, const char *arg)
{
    wb_ask_date(b);
    char addr[URL_MAX] = "";
    if (arg && arg[0]) strlcpy(addr, arg, sizeof(addr));
    else {
        strlcpy(addr, "www.yahoo.com", sizeof(addr));
        if (!inputbox(b->win, "Wayback Machine", "Address to visit:", addr, sizeof(addr))) addr[0] = 0;
    }
    br_go(b, addr[0] ? addr : "about:home", true);
}

static void browser_open(const char *arg, bool wb)
{
    if (s_br) {
        wm_activate(s_br->win);
        if (s_br->wb != wb) {
            wb_set_mode(s_br, wb);
            if (wb) { wb_start(s_br, arg); return; }
            br_go(s_br, (arg && arg[0]) ? arg : "about:home", true);
            return;
        }
        if (arg && arg[0]) br_go(s_br, arg, true);
        return;
    }
    browser_t *b = calloc(1, sizeof(browser_t));
    window_t *w = wm_create(wb ? "Wayback" : "Browser", 600, 400, WIN_RESIZABLE);
    w->icon = wb ? &icon16_app : &icon16_firefox;
    w->user = b;
    b->win = w;
    b->focus_link = -1;
    b->sel_box = -1;
    b->style_on = true;
    strcpy(b->scope, "/*");
    strcpy(b->wb_date, "20050101");
    s_br = b;
    wm_set_menubar(w, wb ? bm_bar_wb : bm_bar);
    b->b_back = ui_button(w, 4, 3, 48, 24, "&Back", on_back);
    b->b_fwd = ui_button(w, 54, 3, 56, 24, "For&ward", on_fwd);
    b->b_reload = ui_button(w, 112, 3, 50, 24, "&Reload", on_reload);
    b->b_home = ui_button(w, 164, 3, 46, 24, wb ? "&Date" : "&Home", on_home);
    b->wb = wb;
    b->url_f = ui_textfield(w, 218, 5, 376, "", URL_MAX - 1);
    b->view = ui_canvas(w, 2, 30, 596, 350, &view_ops, true);
    b->view->flags |= WF_WANT_TAB | WF_WANT_ENTER;
    b->view->flags &= ~WF_WANT_KEYUP;
    b->status = ui_label(w, 6, 384, 580, 14, "");
    w->on_command = br_command;
    w->on_menu_state = br_menu_state;
    w->on_key = br_key;
    w->on_resize = br_resize;
    w->on_destroy = br_destroy;
    w->min_w = 360; w->min_h = 200;
    w->focus = b->view;
    b->pics = true;
    b->timer = timer_add(300, true, br_tick, NULL);
    wm_show(w);
    net_boot();
    if (wb) wb_start(b, arg);
    else br_go(b, (arg && arg[0]) ? arg : "about:home", true);
}

void app_browser(const char *arg) { browser_open(arg, false); }
void app_wayback(const char *arg) { browser_open(arg, true); }
