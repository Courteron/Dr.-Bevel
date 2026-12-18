// PNG decoder. Streams the zlib data through the ROM inflate (tinfl) one 32 KB window at a time, un-filters one
// scan line at a time and reduces the picture on the fly (box average + ordered dither to RGB222), so the memory
// needed depends on the *output* size and on one scan line, not on the size of the picture in the file.
// Supported: all colour types and bit depths, transparency (tRNS for palettes, alpha channels), non-interlaced.
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "png.h"
#include "jpeg.h"
#ifdef PNG_HOST
#include "miniz_shim.h"
#define BIG_ALLOC(n) malloc(n)
#else
#include "miniz.h"
#include "esp_heap_caps.h"
#define BIG_ALLOC(n) heap_caps_malloc((n), MALLOC_CAP_SPIRAM)
#endif

#define MAX_DIM 16384
#define RGB222_(r, g, b) ((uint8_t)((((b) & 3) << 4) | (((g) & 3) << 2) | ((r) & 3)))

typedef struct {
    int w, h, depth, ct, ch, bpp;
    size_t rowbytes;
    uint8_t pal[256][3], pala[256];
    int bg[3];
    uint8_t *buf[2];            // two scan lines (filter byte + data): current and previous
    int cur;                    // which of the two is being filled
    size_t fill;
    int y;                      // next row of the file
    // reduction
    int dw, dh;
    uint32_t *sum, *cnt;        // dw*3 and dw
    int pend_dy, pend_rows;
    uint8_t *out;
    uint8_t *rgb;               // w*3: the current row as RGB
} ctx_t;

static const uint8_t s_bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

static inline int q2(int v, int x, int y)
{
    v += (s_bayer[y & 3][x & 3] * 85) / 16 - 40;
    if (v < 0) v = 0;
    v = (v + 42) / 85;
    return v > 3 ? 3 : v;
}

static void flush_dest_row(ctx_t *c)
{
    if (c->pend_rows == 0) return;
    uint8_t *o = c->out + (size_t)c->pend_dy * c->dw;
    for (int x = 0; x < c->dw; x++) {
        uint32_t n = c->cnt[x] ? c->cnt[x] : 1;
        int r = c->sum[x * 3] / n, g = c->sum[x * 3 + 1] / n, b = c->sum[x * 3 + 2] / n;
        o[x] = RGB222_(q2(r, x, c->pend_dy), q2(g, x, c->pend_dy), q2(b, x, c->pend_dy));
    }
    memset(c->sum, 0, (size_t)c->dw * 3 * sizeof(uint32_t));
    memset(c->cnt, 0, (size_t)c->dw * sizeof(uint32_t));
    c->pend_rows = 0;
}

static inline int sample(const uint8_t *row, int x, int depth)
{
    int bit = x * depth;
    int sh = 8 - depth - (bit & 7);
    return (row[bit >> 3] >> sh) & ((1 << depth) - 1);
}

static void emit_row(ctx_t *c, const uint8_t *p)
{
    int w = c->w, d = c->depth;
    for (int x = 0; x < w; x++) {
        int r, g, b, a = 255;
        switch (c->ct) {
        case 0: {
            int v = d == 8 ? p[x] : d == 16 ? p[x * 2] : sample(p, x, d) * 255 / ((1 << d) - 1);
            r = g = b = v;
            break;
        }
        case 3: {
            int i = d == 8 ? p[x] : sample(p, x, d);
            r = c->pal[i][0]; g = c->pal[i][1]; b = c->pal[i][2]; a = c->pala[i];
            break;
        }
        case 2:
            if (d == 8) { r = p[x * 3]; g = p[x * 3 + 1]; b = p[x * 3 + 2]; }
            else { r = p[x * 6]; g = p[x * 6 + 2]; b = p[x * 6 + 4]; }
            break;
        case 4:
            if (d == 8) { r = g = b = p[x * 2]; a = p[x * 2 + 1]; }
            else { r = g = b = p[x * 4]; a = p[x * 4 + 2]; }
            break;
        default:
            if (d == 8) { r = p[x * 4]; g = p[x * 4 + 1]; b = p[x * 4 + 2]; a = p[x * 4 + 3]; }
            else { r = p[x * 8]; g = p[x * 8 + 2]; b = p[x * 8 + 4]; a = p[x * 8 + 6]; }
            break;
        }
        if (a < 255) {
            r = (r * a + c->bg[0] * (255 - a)) / 255;
            g = (g * a + c->bg[1] * (255 - a)) / 255;
            b = (b * a + c->bg[2] * (255 - a)) / 255;
        }
        c->rgb[x * 3] = r; c->rgb[x * 3 + 1] = g; c->rgb[x * 3 + 2] = b;
    }
    int dy = (int)(((int64_t)c->y * c->dh) / c->h);
    if (c->pend_rows && dy != c->pend_dy) flush_dest_row(c);
    c->pend_dy = dy;
    c->pend_rows++;
    int dx = 0, e = 0;
    for (int x = 0; x < w; x++) {
        c->sum[dx * 3] += c->rgb[x * 3]; c->sum[dx * 3 + 1] += c->rgb[x * 3 + 1]; c->sum[dx * 3 + 2] += c->rgb[x * 3 + 2];
        c->cnt[dx]++;
        e += c->dw;
        if (e >= w) { e -= w; dx++; }
    }
}

static inline int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
}

// A complete scan line is in buf[cur]: un-filter it, reduce it, make it the "previous" one.
static int finish_row(ctx_t *c)
{
    uint8_t *row = c->buf[c->cur] + 1, *prev = c->buf[c->cur ^ 1] + 1;
    int f = c->buf[c->cur][0], bpp = c->bpp;
    size_t n = c->rowbytes;
    switch (f) {
    case 0: break;
    case 1: for (size_t i = bpp; i < n; i++) row[i] += row[i - bpp]; break;
    case 2: for (size_t i = 0; i < n; i++) row[i] += prev[i]; break;
    case 3:
        for (size_t i = 0; i < n; i++) row[i] += ((i >= (size_t)bpp ? row[i - bpp] : 0) + prev[i]) >> 1;
        break;
    case 4:
        for (size_t i = 0; i < n; i++)
            row[i] += paeth(i >= (size_t)bpp ? row[i - bpp] : 0, prev[i], i >= (size_t)bpp ? prev[i - bpp] : 0);
        break;
    default: return -1;
    }
    emit_row(c, row);
    c->y++;
    c->cur ^= 1;
    c->fill = 0;
    return 0;
}

// Raw (inflated) bytes in, scan lines out. Returns <0 on a bad filter byte.
static int feed(ctx_t *c, const uint8_t *p, size_t n)
{
    while (n && c->y < c->h) {
        size_t need = 1 + c->rowbytes - c->fill, take = n < need ? n : need;
        memcpy(c->buf[c->cur] + c->fill, p, take);
        c->fill += take; p += take; n -= take;
        if (c->fill == 1 + c->rowbytes && finish_row(c) < 0) return -1;
    }
    return 0;
}

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

int img_is_png(const uint8_t *d, size_t n)
{
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    return n >= 8 && !memcmp(d, sig, 8);
}

static int png_decode(const uint8_t *d, size_t len, int max_w, int max_h, uint32_t bg, img_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!img_is_png(d, len)) return IMG_E_FORMAT;
    if (len < 8 + 25 || memcmp(d + 12, "IHDR", 4)) return IMG_E_CORRUPT;
    ctx_t *c = calloc(1, sizeof(ctx_t));
    if (!c) return IMG_E_MEMORY;
    int rc = IMG_E_CORRUPT;
    tinfl_decompressor *dec = NULL;
    uint8_t *dict = NULL;
    c->w = be32(d + 16); c->h = be32(d + 20);
    c->depth = d[24]; c->ct = d[25];
    if (c->w < 1 || c->h < 1 || c->w > MAX_DIM || c->h > MAX_DIM) goto fail;
    if (d[26] != 0 || d[27] != 0) goto fail;
    if (d[28] != 0) { rc = IMG_E_UNSUPPORTED; goto fail; }              // interlaced
    static const int ok_depths[7] = {0x1F, 0, 0x18, 0x0F, 0x18, 0, 0x18};   // bit mask of 1,2,4,8,16 allowed per colour type
    if (c->ct > 6 || !ok_depths[c->ct]) goto fail;
    {
        int bit = c->depth == 1 ? 0 : c->depth == 2 ? 1 : c->depth == 4 ? 2 : c->depth == 8 ? 3 : c->depth == 16 ? 4 : -1;
        if (bit < 0 || !(ok_depths[c->ct] & (1 << bit))) goto fail;
    }
    c->ch = c->ct == 0 ? 1 : c->ct == 2 ? 3 : c->ct == 3 ? 1 : c->ct == 4 ? 2 : 4;
    c->bpp = (c->depth * c->ch) / 8; if (c->bpp < 1) c->bpp = 1;
    c->rowbytes = ((size_t)c->w * c->depth * c->ch + 7) / 8;
    c->bg[0] = (bg >> 16) & 255; c->bg[1] = (bg >> 8) & 255; c->bg[2] = bg & 255;
    for (int i = 0; i < 256; i++) c->pala[i] = 255;
    // reduction: never enlarge
    c->dw = c->w; c->dh = c->h;
    if (c->w > max_w || c->h > max_h) {
        int64_t sw = (int64_t)max_w * 65536 / c->w, sh = (int64_t)max_h * 65536 / c->h;
        int64_t s = sw < sh ? sw : sh;
        c->dw = (int)((int64_t)c->w * s / 65536); c->dh = (int)((int64_t)c->h * s / 65536);
        if (c->dw < 1) c->dw = 1;
        if (c->dh < 1) c->dh = 1;
    }
    rc = IMG_E_MEMORY;
    c->buf[0] = BIG_ALLOC(c->rowbytes + 1); c->buf[1] = BIG_ALLOC(c->rowbytes + 1);
    c->rgb = BIG_ALLOC((size_t)c->w * 3);
    c->sum = BIG_ALLOC((size_t)c->dw * 3 * sizeof(uint32_t)); c->cnt = BIG_ALLOC((size_t)c->dw * sizeof(uint32_t));
    c->out = BIG_ALLOC((size_t)c->dw * c->dh);
    dec = malloc(sizeof(tinfl_decompressor));
    dict = BIG_ALLOC(TINFL_LZ_DICT_SIZE);
    if (!c->buf[0] || !c->buf[1] || !c->rgb || !c->sum || !c->cnt || !c->out || !dec || !dict) goto fail;
    memset(c->buf[0], 0, c->rowbytes + 1); memset(c->buf[1], 0, c->rowbytes + 1);
    memset(c->sum, 0, (size_t)c->dw * 3 * sizeof(uint32_t)); memset(c->cnt, 0, (size_t)c->dw * sizeof(uint32_t));
    memset(c->out, RGB222_(c->bg[0] / 85, c->bg[1] / 85, c->bg[2] / 85), (size_t)c->dw * c->dh);

    tinfl_init(dec);
    size_t dict_ofs = 0, pos = 8;
    bool done = false, bad = false;
    while (pos + 12 <= len && !done && !bad && c->y < c->h) {
        size_t clen = be32(d + pos);
        const uint8_t *type = d + pos + 4, *data = d + pos + 8;
        bool cut = clen > len - pos - 12;           // the file ends inside this chunk
        if (cut) clen = len - pos - 8 > 0 ? len - pos - 8 : 0;
        if (!memcmp(type, "PLTE", 4)) {
            int n = clen / 3; if (n > 256) n = 256;
            for (int i = 0; i < n; i++) memcpy(c->pal[i], data + i * 3, 3);
        } else if (!memcmp(type, "tRNS", 4) && c->ct == 3) {
            for (size_t i = 0; i < clen && i < 256; i++) c->pala[i] = data[i];
        } else if (!memcmp(type, "IDAT", 4)) {
            bool more = !cut && pos + 12 + clen + 8 <= len && !memcmp(d + pos + 12 + clen + 4, "IDAT", 4);
            const uint8_t *p = data;
            size_t left = clen;
            for (;;) {
                size_t in_sz = left, out_sz = TINFL_LZ_DICT_SIZE - dict_ofs;
                int st = tinfl_decompress(dec, p, &in_sz, dict, dict + dict_ofs, &out_sz,
                                          TINFL_FLAG_PARSE_ZLIB_HEADER | (more || cut ? TINFL_FLAG_HAS_MORE_INPUT : 0));
                p += in_sz; left -= in_sz;
                if (out_sz) {
                    if (feed(c, dict + dict_ofs, out_sz) < 0) { bad = true; break; }
                    dict_ofs = (dict_ofs + out_sz) & (TINFL_LZ_DICT_SIZE - 1);
                }
                if (st < 0) { bad = true; break; }
                if (st == TINFL_STATUS_DONE) { done = true; break; }
                if (st == TINFL_STATUS_NEEDS_MORE_INPUT && left == 0) break;
                if (c->y >= c->h) break;
            }
        } else if (!memcmp(type, "IEND", 4)) break;
        if (cut) break;
        pos += 12 + clen;
    }
    flush_dest_row(c);
    if (c->y == 0) { rc = IMG_E_CORRUPT; goto fail; }
    out->px = c->out; c->out = NULL;
    out->w = c->dw; out->h = c->dh; out->src_w = c->w; out->src_h = c->h;
    out->truncated = c->y < c->h;
    rc = IMG_OK;
fail:
    free(dec); free(dict);
    free(c->buf[0]); free(c->buf[1]); free(c->rgb); free(c->sum); free(c->cnt); free(c->out);
    free(c);
    return rc;
}

int img_decode(const uint8_t *data, size_t len, int max_w, int max_h, uint32_t bg, img_t *out)
{
    if (max_w < 1) max_w = 1;
    if (max_h < 1) max_h = 1;
    if (img_is_png(data, len)) return png_decode(data, len, max_w, max_h, bg, out);
    if (img_is_jpeg(data, len)) return jpeg_to_img(data, len, max_w, max_h, bg, out);
    memset(out, 0, sizeof(*out));
    return IMG_E_FORMAT;
}

int img_is_jpeg(const uint8_t *d, size_t n) { return jpeg_is(d, n); }
int img_is_image(const uint8_t *d, size_t n) { return img_is_png(d, n) || jpeg_is(d, n); }

const char *img_error_text(int code)
{
    switch (code) {
    case IMG_E_FORMAT: return "This kind of picture is not supported yet (only PNG and JPEG).";
    case IMG_E_CORRUPT: return "The picture file is damaged.";
    case IMG_E_UNSUPPORTED: return "Interlaced PNG pictures are not supported yet.";
    case IMG_E_MEMORY: return "Not enough memory to decode this picture.";
    case IMG_E_TOO_BIG: return "This picture is too large to be decoded here.";
    case IMG_E_JPEG_KIND: return "This kind of JPEG is not supported (CMYK, 12-bit, arithmetic coding or lossless).";
    default: return "The picture could not be shown.";
    }
}
