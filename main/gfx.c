// 2D renderer. Hot paths live in IRAM and write whole words / 128-bit PIE vectors.
#include <string.h>
#include "gfx.h"
#include "display.h"
#include "esp_attr.h"

// colour balance (Settings): every colour drawn goes through the lookup table unless it is the identity
#define BM(c) (display_bal_id ? (uint8_t)(c) : display_bal_lut[(c) & 63])

bool rect_intersect(rect_t *out, const rect_t *a, const rect_t *b)
{
    int x0 = a->x > b->x ? a->x : b->x;
    int y0 = a->y > b->y ? a->y : b->y;
    int x1 = a->x + a->w < b->x + b->w ? a->x + a->w : b->x + b->w;
    int y1 = a->y + a->h < b->y + b->h ? a->y + a->h : b->y + b->h;
    if (x1 <= x0 || y1 <= y0) { out->x = out->y = out->w = out->h = 0; return false; }
    out->x = x0; out->y = y0; out->w = x1 - x0; out->h = y1 - y0;
    return true;
}

void rect_union(rect_t *out, const rect_t *a, const rect_t *b)
{
    if (rect_empty(a)) { *out = *b; return; }
    if (rect_empty(b)) { *out = *a; return; }
    int x0 = a->x < b->x ? a->x : b->x;
    int y0 = a->y < b->y ? a->y : b->y;
    int x1 = a->x + a->w > b->x + b->w ? a->x + a->w : b->x + b->w;
    int y1 = a->y + a->h > b->y + b->h ? a->y + a->h : b->y + b->h;
    out->x = x0; out->y = y0; out->w = x1 - x0; out->h = y1 - y0;
}

// ---------------------------------------------------------------- kernels

void IRAM_ATTR k_copy(uint8_t *dst, const uint8_t *src, int n)
{
    if (n >= 64 && (((uintptr_t)dst ^ (uintptr_t)src) & 15) == 0) {
        int head = (16 - ((uintptr_t)dst & 15)) & 15;
        if (head) { memcpy(dst, src, head); dst += head; src += head; n -= head; }
        int blocks = n >> 4;
        pie_copy16(dst, src, blocks);
        dst += blocks << 4; src += blocks << 4; n &= 15;
    }
    if (n) memcpy(dst, src, n);
}

void IRAM_ATTR k_fill(uint8_t *dst, uint8_t c, int n)
{
    if (n >= 64) {
        int head = (16 - ((uintptr_t)dst & 15)) & 15;
        if (head) { memset(dst, c, head); dst += head; n -= head; }
        int blocks = n >> 4;
        pie_fill16(dst, c, blocks);
        dst += blocks << 4; n &= 15;
    }
    // short tail / short runs
    while (n >= 4) { uint32_t v = c * 0x01010101u; memcpy(dst, &v, 4); dst += 4; n -= 4; }
    while (n-- > 0) *dst++ = c;
}

// ---------------------------------------------------------------- context

void gfx_init(gfx_t *g, uint8_t *px, int stride, int sx, int sy, int w, int h)
{
    g->px = px; g->stride = stride; g->sx = sx; g->sy = sy;
    g->cx0 = sx; g->cy0 = sy; g->cx1 = sx + w; g->cy1 = sy + h;
    g->ox = 0; g->oy = 0;
}

bool gfx_clip(gfx_t *g, int x, int y, int w, int h)
{
    x += g->ox; y += g->oy;
    if (x > g->cx0) g->cx0 = x;
    if (y > g->cy0) g->cy0 = y;
    if (x + w < g->cx1) g->cx1 = x + w;
    if (y + h < g->cy1) g->cy1 = y + h;
    return g->cx1 > g->cx0 && g->cy1 > g->cy0;
}

bool gfx_visible(const gfx_t *g, int x, int y, int w, int h)
{
    x += g->ox; y += g->oy;
    return x < g->cx1 && y < g->cy1 && x + w > g->cx0 && y + h > g->cy0;
}

#define ROWPTR(g, wx, wy) ((g)->px + ((wy) - (g)->sy) * (g)->stride + ((wx) - (g)->sx))

// Clip a local rectangle to world coordinates. Returns false if empty.
static inline bool clip_rect(const gfx_t *g, int *x, int *y, int *w, int *h)
{
    int x0 = *x + g->ox, y0 = *y + g->oy;
    int x1 = x0 + *w, y1 = y0 + *h;
    if (x0 < g->cx0) x0 = g->cx0;
    if (y0 < g->cy0) y0 = g->cy0;
    if (x1 > g->cx1) x1 = g->cx1;
    if (y1 > g->cy1) y1 = g->cy1;
    if (x1 <= x0 || y1 <= y0) return false;
    *x = x0; *y = y0; *w = x1 - x0; *h = y1 - y0;
    return true;
}

// ---------------------------------------------------------------- primitives

void IRAM_ATTR gfx_fill(gfx_t *g, int x, int y, int w, int h, uint8_t c)
{
    if (!clip_rect(g, &x, &y, &w, &h)) return;
    c = BM(c);
    uint8_t *d = ROWPTR(g, x, y);
    if (w >= 64) {
        for (; h > 0; h--, d += g->stride) k_fill(d, c, w);
    } else {
        for (; h > 0; h--, d += g->stride) memset(d, c, w);
    }
}

void IRAM_ATTR gfx_hline(gfx_t *g, int x, int y, int w, uint8_t c)
{
    int h = 1;
    if (!clip_rect(g, &x, &y, &w, &h)) return;
    memset(ROWPTR(g, x, y), BM(c), w);
}

void IRAM_ATTR gfx_vline(gfx_t *g, int x, int y, int h, uint8_t c)
{
    int w = 1;
    if (!clip_rect(g, &x, &y, &w, &h)) return;
    c = BM(c);
    uint8_t *d = ROWPTR(g, x, y);
    for (; h > 0; h--, d += g->stride) *d = c;
}

void gfx_frame(gfx_t *g, int x, int y, int w, int h, uint8_t c)
{
    if (w <= 0 || h <= 0) return;
    gfx_hline(g, x, y, w, c);
    gfx_hline(g, x, y + h - 1, w, c);
    gfx_vline(g, x, y + 1, h - 2, c);
    gfx_vline(g, x + w - 1, y + 1, h - 2, c);
}

void gfx_bevel(gfx_t *g, int x, int y, int w, int h, uint8_t tl, uint8_t br)
{
    if (w <= 0 || h <= 0) return;
    gfx_hline(g, x, y, w - 1, tl);
    gfx_vline(g, x, y + 1, h - 2, tl);
    gfx_hline(g, x, y + h - 1, w, br);
    gfx_vline(g, x + w - 1, y, h - 1, br);
}

void IRAM_ATTR gfx_pixel(gfx_t *g, int x, int y, uint8_t c)
{
    x += g->ox; y += g->oy;
    if (x < g->cx0 || x >= g->cx1 || y < g->cy0 || y >= g->cy1) return;
    *ROWPTR(g, x, y) = BM(c);
}

void gfx_line(gfx_t *g, int x0, int y0, int x1, int y1, uint8_t c)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        gfx_pixel(g, x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void IRAM_ATTR gfx_checker(gfx_t *g, int x, int y, int w, int h, uint8_t c0, uint8_t c1)
{
    if (!clip_rect(g, &x, &y, &w, &h)) return;
    c0 = BM(c0); c1 = BM(c1);
    for (int j = 0; j < h; j++) {
        uint8_t *d = ROWPTR(g, x, y + j);
        int ph = (x + y + j) & 1;
        for (int i = 0; i < w; i++) d[i] = ((i + ph) & 1) ? c1 : c0;
    }
}

void gfx_dotted(gfx_t *g, int x, int y, int w, int h, uint8_t c)
{
    for (int i = 0; i < w; i++) {
        if (((x + i + y) & 1) == 0) gfx_pixel(g, x + i, y, c);
        if (((x + i + y + h - 1) & 1) == 0) gfx_pixel(g, x + i, y + h - 1, c);
    }
    for (int j = 1; j < h - 1; j++) {
        if (((x + y + j) & 1) == 0) gfx_pixel(g, x, y + j, c);
        if (((x + w - 1 + y + j) & 1) == 0) gfx_pixel(g, x + w - 1, y + j, c);
    }
}

void IRAM_ATTR gfx_bitmap(gfx_t *g, int x, int y, const bitmap_t *b)
{
    int w = b->w, h = b->h;
    int lx = x + g->ox, ly = y + g->oy;
    if (!clip_rect(g, &x, &y, &w, &h)) return;
    const uint8_t *s = b->px + (y - ly) * b->w + (x - lx);
    uint8_t *d = ROWPTR(g, x, y);
    for (; h > 0; h--, s += b->w, d += g->stride) {
        for (int i = 0; i < w; i++) {
            uint8_t p = s[i];
            if (p != 0xFF) d[i] = BM(p);
        }
    }
}

void gfx_bitmap_tint(gfx_t *g, int x, int y, const bitmap_t *b, uint8_t c)
{
    int w = b->w, h = b->h;
    int lx = x + g->ox, ly = y + g->oy;
    if (!clip_rect(g, &x, &y, &w, &h)) return;
    const uint8_t *s = b->px + (y - ly) * b->w + (x - lx);
    c = BM(c);
    uint8_t *d = ROWPTR(g, x, y);
    for (int j = 0; j < h; j++, s += b->w, d += g->stride) {
        for (int i = 0; i < w; i++) {
            uint8_t p = s[i];
            if (p != 0xFF) d[i] = ((x + i + y + j) & 1) ? c : BM(p);
        }
    }
}

void IRAM_ATTR gfx_blit(gfx_t *g, int x, int y, int w, int h, const uint8_t *src, int src_stride)
{
    int lx = x + g->ox, ly = y + g->oy;
    if (!clip_rect(g, &x, &y, &w, &h)) return;
    const uint8_t *s = src + (y - ly) * src_stride + (x - lx);
    uint8_t *d = ROWPTR(g, x, y);
    if (display_bal_id) { for (; h > 0; h--, s += src_stride, d += g->stride) k_copy(d, s, w); }
    else { for (; h > 0; h--, s += src_stride, d += g->stride) for (int i = 0; i < w; i++) d[i] = display_bal_lut[s[i] & 63]; }
}

// Draw one row of up to 16 pixels; bit 15 of 'bits' is the pixel at world x.
static inline void IRAM_ATTR put_bits(const gfx_t *g, uint8_t *row, int x, uint32_t bits, uint8_t c)
{
    c = BM(c);
    // mask off pixels outside the clip
    if (x < g->cx0) {
        int cut = g->cx0 - x;
        if (cut >= 16) return;
        bits &= 0xFFFFu >> cut;
    }
    if (x + 16 > g->cx1) {
        int keep = g->cx1 - x;
        if (keep <= 0) return;
        bits &= ~(0xFFFFu >> keep);
    }
    uint8_t *d = row + (x - g->sx);
    while (bits) {
        int i = __builtin_clz(bits) - 16;
        d[i] = c;
        bits &= ~(0x8000u >> i);
    }
}

void IRAM_ATTR gfx_glyph16(gfx_t *g, int x, int y, const uint16_t *rows, int w, int h, uint8_t c)
{
    x += g->ox; y += g->oy;
    if (x >= g->cx1 || x + 16 <= g->cx0) return;
    int j0 = y < g->cy0 ? g->cy0 - y : 0;
    int j1 = y + h > g->cy1 ? g->cy1 - y : h;
    (void)w;
    for (int j = j0; j < j1; j++) {
        uint32_t bits = rows[j];
        if (bits) put_bits(g, g->px + (y + j - g->sy) * g->stride, x, bits, c);
    }
}

// ---------------------------------------------------------------- text

// On the small SPI screen the UI fonts are drawn with the 8x16 font (+33 % taller, caps 10 px instead of 8).
// Its baseline is 2 rows lower than the UI font's, so it is drawn 2 rows higher: every position and row height
// that was laid out for the 12 px font stays valid. The advance is fixed (8 px, 9 px for bold).
#define BIG_FONT_DY 2
static inline bool big_font(void) { return LCD_BIG_FONT && scr_w == LCD_W; }

int gfx_font_h(int font) { return font == FONT_MONO ? 16 : FONT_UI_H; }

// Text is UTF-8, and the fonts cover ASCII plus the accented letters the keyboard layouts
// type. One glyph is one byte (ASCII) or two bytes (the accents), so text walks by glyphs:
// gfx_glyph gives the row of the font tables to draw and how many bytes the glyph is, and
// gfx_glyph_back how many bytes the glyph before a caret spans, so Backspace deletes a
// whole accented letter and not half of it.
int gfx_glyph(const char *s, int i, int len, int *bytes)
{
    unsigned char c = (unsigned char)s[i];
    int row;
    if (c < 0x80) {
        *bytes = 1;
        row = font_glyph_index[c];
    } else if ((c & 0xE0) == 0xC0 && i + 1 < len) {
        unsigned cp = ((c & 0x1F) << 6) | ((unsigned char)s[i + 1] & 0x3F);
        *bytes = 2;
        row = cp <= 255 ? font_glyph_index[cp] : 0xFFFF;
    } else {
        *bytes = 1;
        row = 0xFFFF;
    }
    return row == 0xFFFF ? font_glyph_index['?'] : row;
}

int gfx_glyphs(const char *s, int len)
{
    if (len < 0) len = strlen(s);
    int n = 0;
    for (int i = 0; i < len;) {
        int b;
        gfx_glyph(s, i, len, &b);
        i += b;
        n++;
    }
    return n;
}

int gfx_glyph_back(const char *s, int pos)
{
    if (pos >= 2 && (s[pos - 2] & 0xC0) == 0xC0) return 2;
    return 1;
}

// how far the pen moves after a glyph
static inline int glyph_adv(int row, int font, bool bold)
{
    if (font == FONT_MONO) return 8;
    if (big_font()) return 8 + (bold ? 1 : 0);
    return font_ui_adv[row] + (bold ? 1 : 0);
}

int IRAM_ATTR gfx_text_w(const char *s, int len, int font)
{
    if (len < 0) len = strlen(s);
    bool bold = font == FONT_UI_BOLD;
    int w = 0;
    for (int i = 0; i < len;) {
        int n;
        w += glyph_adv(gfx_glyph(s, i, len, &n), font, bold);
        i += n;
    }
    return w;
}

int IRAM_ATTR gfx_text(gfx_t *g, int x, int y, const char *s, int len, int font, uint8_t fg)
{
    if (len < 0) len = strlen(s);
    int wx = x + g->ox, wy = y + g->oy;
    int h = gfx_font_h(font);
    int start = wx;
    bool big = font != FONT_MONO && big_font();
    if (big) { wy -= BIG_FONT_DY; h = 16; }
    if (wy >= g->cy1 || wy + h <= g->cy0) return gfx_text_w(s, len, font);
    int j0 = wy < g->cy0 ? g->cy0 - wy : 0;
    int j1 = wy + h > g->cy1 ? g->cy1 - wy : h;
    uint8_t *row0 = g->px + (wy - g->sy) * g->stride;
    bool bold = font == FONT_UI_BOLD;
    for (int i = 0; i < len;) {
        int n;
        int gi = gfx_glyph(s, i, len, &n);
        i += n;
        int adv = glyph_adv(gi, font, bold);
        if (wx < g->cx1) {
            if (font == FONT_MONO || big) {
                if (wx + 8 > g->cx0) {
                    const uint8_t *gl = font_mono[gi];
                    for (int j = j0; j < j1; j++) {
                        uint32_t bits = (uint32_t)gl[j] << 8;
                        if (big && bold) bits |= bits >> 1;
                        if (bits) put_bits(g, row0 + j * g->stride, wx, bits, fg);
                    }
                }
            } else if (wx + 16 > g->cx0) {
                const uint16_t *gl = font_ui_rows[gi];
                for (int j = j0; j < j1; j++) {
                    uint32_t bits = gl[j];
                    if (bold) bits |= bits >> 1;
                    if (bits) put_bits(g, row0 + j * g->stride, wx, bits, fg);
                }
            }
        }
        wx += adv;
    }
    return wx - start;
}

int gfx_glyph_adv(int src, int gi) { return src ? 8 : font_ui_adv[gi]; }

int gfx_glyph_info(int src, int gi, uint16_t *rows, int *h)
{
    if (src) {
        for (int j = 0; j < 16; j++) rows[j] = (uint16_t)((uint16_t)font_mono[gi][j] << 8);
        *h = 16;
        return 8;
    }
    for (int j = 0; j < FONT_UI_H; j++) rows[j] = font_ui_rows[gi][j];
    *h = FONT_UI_H;
    return font_ui_adv[gi];
}

int gfx_label_w(const char *s, int font)
{
    int len = strlen(s), w = 0;
    for (int i = 0; i < len;) {
        if (s[i] == '&') { i++; if (i >= len) break; }
        int n;
        gfx_glyph(s, i, len, &n);
        w += gfx_text_w(s + i, n, font);
        i += n;
    }
    return w;
}

int gfx_label(gfx_t *g, int x, int y, const char *s, int font, uint8_t fg, bool underline)
{
    int len = strlen(s), x0 = x;
    for (int i = 0; i < len;) {
        bool mn = false;
        if (s[i] == '&') { i++; if (i >= len) break; mn = s[i] != '&'; }
        int n;
        gfx_glyph(s, i, len, &n);
        int adv = gfx_text(g, x, y, s + i, n, font, fg);
        if (mn && underline) gfx_hline(g, x, y + (font == FONT_MONO ? 14 : FONT_UI_BASELINE + 2), adv - 1, fg);
        x += adv;
        i += n;
    }
    return x - x0;
}

char gfx_label_mnemonic(const char *s)
{
    for (; *s; s++) {
        if (*s == '&') {
            s++;
            if (!*s) break;
            if (*s != '&') return (*s >= 'A' && *s <= 'Z') ? *s + 32 : *s;
        }
    }
    return 0;
}
