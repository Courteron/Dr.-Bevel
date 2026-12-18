// JPEG decoder for Bevel OS (see jpeg.h).
//
// * Baseline / extended sequential JPEG with one interleaved scan streams: one MCU row at a time is decoded, transformed
//   and handed to the caller, so memory does not depend on the size of the picture.
// * Progressive JPEG keeps the coefficients of the whole picture. To bound the memory, only the k x k lowest frequencies
//   of each 8 x 8 block are stored when the picture is decoded at scale k/8 (k = 1 is the DC term alone), plus one bit per
//   coefficient telling whether it is non-zero: the refinement scans need that to stay in step with the bit stream.
// * At scale k/8 each block is transformed with a k x k inverse DCT: a picture shown as a 100 x 100 thumbnail is
//   decoded at 1/8 without ever computing a full IDCT.
// Not supported: arithmetic coding, lossless, 12-bit, CMYK, several non-interleaved scans in a sequential file.
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "jpeg.h"
#if defined(IMG_HOST) || defined(PNG_HOST)
#define BIG_ALLOC(n)  malloc(n)
#define BIG_CALLOC(n) calloc(1, (n))
#else
#include "esp_heap_caps.h"
#define BIG_ALLOC(n)  heap_caps_malloc((n), MALLOC_CAP_SPIRAM)
#define BIG_CALLOC(n) heap_caps_calloc(1, (n), MALLOC_CAP_SPIRAM)
#endif

#define MAXC 3
#ifndef JPEG_COEF_BUDGET
#define JPEG_COEF_BUDGET (3u * 1024 * 1024)     // coefficient memory a progressive picture may use
#endif
#define COEF_BUDGET JPEG_COEF_BUDGET

static const uint8_t zig[64 + 16] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
    63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63};

typedef struct {
    uint16_t fast[512];         // codes of up to 9 bits: (length << 8) | symbol; 0 = longer
    int maxcode[18], mincode[17], valptr[17];
    uint8_t vals[256];
    bool ok;
} huff_t;

typedef struct {
    int id, h, v, tq;
    int bw, bh;                 // blocks per row / column, padded to whole MCUs
    int cw, ch;                 // blocks that exist (the size of a non-interleaved scan)
    uint16_t q[64];             // quantisation table, natural order
    bool qset;
    int pred;
    int td, ta;
    int16_t *coef;              // progressive: bw * bh blocks of k * k coefficients
    uint64_t *nz;               // progressive: bit n set = coefficient n (natural order) is non-zero
    uint8_t *plane;             // samples of the current MCU row after the IDCT
    int pw;
    uint16_t *xmap;             // output column -> plane column
} comp_t;

typedef struct { int ns; comp_t *c[MAXC]; int ss, se, ah, al; } scan_t;

struct jpeg {
    const uint8_t *d;
    size_t n, pos;
    int w, h, ncomp, prog, hmax, vmax, mcux, mcuy, restart, adobe;
    bool have_frame, rgb_direct, corrupt;
    uint16_t qt[4][64];
    bool qt_ok[4];
    huff_t dc[4], ac[4];
    comp_t c[MAXC];
    uint32_t bitbuf;
    int bitcnt, padbits, marker;
    bool starved;
    int eobrun, k;
    int cr_r[256], cb_b[256], cr_g[256], cb_g[256];
};

// ---------------------------------------------------------------------------------------------------- bit reader

static void fill_bits(jpeg_t *j)
{
    while (j->bitcnt <= 24) {
        uint32_t c = 0;
        if (!j->marker) {
            if (j->pos >= j->n) j->marker = 0xD9;
            else {
                c = j->d[j->pos];
                if (c == 0xFF) {
                    int m = j->pos + 1 < j->n ? j->d[j->pos + 1] : 0xD9;
                    if (m == 0) j->pos += 2;
                    else if (m == 0xFF) { j->pos++; continue; }      // fill byte
                    else j->marker = m;                              // leave pos on the 0xFF
                } else j->pos++;
            }
        }
        if (j->marker) { c = 0; j->padbits += 8; }                    // past the data: zero bits, remembered as made up
        j->bitbuf = (j->bitbuf << 8) | c;
        j->bitcnt += 8;
    }
}

static inline void consume(jpeg_t *j, int n)
{
    j->bitcnt -= n;
    if (j->bitcnt < j->padbits) { j->starved = true; j->padbits = j->bitcnt; }
}

static inline int getbits(jpeg_t *j, int n)
{
    if (n <= 0) return 0;
    if (j->bitcnt < n) fill_bits(j);
    consume(j, n);
    return (int)((j->bitbuf >> j->bitcnt) & ((1u << n) - 1));
}

static int huff_decode(jpeg_t *j, const huff_t *h)
{
    if (j->bitcnt < 16) fill_bits(j);
    unsigned f = h->fast[(j->bitbuf >> (j->bitcnt - 9)) & 511];
    if (f) { consume(j, (int)(f >> 8)); return (int)(f & 255); }
    for (int l = 10; l <= 16; l++) {
        int code = (int)((j->bitbuf >> (j->bitcnt - l)) & ((1u << l) - 1));
        if (code <= h->maxcode[l]) {
            consume(j, l);
            return h->vals[(h->valptr[l] + code - h->mincode[l]) & 255];
        }
    }
    j->corrupt = true;
    consume(j, 16);
    return -1;
}

static inline int extend(int v, int t) { return v < (1 << (t - 1)) ? v - (1 << t) + 1 : v; }
static inline int clamp8(int v) { return (unsigned)v > 255 ? (v < 0 ? 0 : 255) : v; }
static inline int clampc(int v) { return v > 8191 ? 8191 : v < -8191 ? -8191 : v; }
static inline int clamp16(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

static void reset_bits(jpeg_t *j)
{
    j->bitbuf = 0; j->bitcnt = 0; j->padbits = 0; j->marker = 0; j->starved = false;
}

// ----------------------------------------------------------------------------------------------------- markers

static inline int rd16(const uint8_t *p) { return (p[0] << 8) | p[1]; }

// Moves to the next marker at or after pos; returns its code and leaves pos just after it, or -1.
static int find_marker(jpeg_t *j)
{
    while (j->pos + 1 < j->n) {
        if (j->d[j->pos] == 0xFF) {
            int m = j->d[j->pos + 1];
            if (m == 0xFF) { j->pos++; continue; }
            if (m != 0) { j->pos += 2; return m; }
        }
        j->pos++;
    }
    return -1;
}

// After a restart interval: skips to the RSTn marker and resets the decoder state. -1 if there is none.
static int do_restart(jpeg_t *j)
{
    j->bitcnt = 0; j->bitbuf = 0; j->padbits = 0;
    if (!j->marker) {
        while (j->pos + 1 < j->n && !(j->d[j->pos] == 0xFF && j->d[j->pos + 1] != 0 && j->d[j->pos + 1] != 0xFF)) j->pos++;
        if (j->pos + 1 >= j->n) return -1;
        j->marker = j->d[j->pos + 1];
    }
    if (j->marker < 0xD0 || j->marker > 0xD7) return -1;
    j->pos += 2;
    j->marker = 0;
    j->starved = false;
    j->eobrun = 0;
    for (int i = 0; i < j->ncomp; i++) j->c[i].pred = 0;
    return 0;
}

static int parse_dqt(jpeg_t *j, const uint8_t *s, int n)
{
    while (n >= 1) {
        int pq = s[0] >> 4, tq = s[0] & 15;
        if (tq > 3 || pq > 1) return IMG_E_CORRUPT;
        int need = 1 + 64 * (pq ? 2 : 1);
        if (n < need) return IMG_E_CORRUPT;
        for (int i = 0; i < 64; i++) j->qt[tq][zig[i]] = (uint16_t)(pq ? rd16(s + 1 + 2 * i) : s[1 + i]);
        j->qt_ok[tq] = true;
        s += need; n -= need;
    }
    return IMG_OK;
}

static int parse_dht(jpeg_t *j, const uint8_t *s, int n)
{
    while (n >= 17) {
        int tc = s[0] >> 4, th = s[0] & 15;
        if (tc > 1 || th > 3) return IMG_E_CORRUPT;
        const uint8_t *bits = s + 1;
        int total = 0;
        for (int i = 0; i < 16; i++) total += bits[i];
        if (total > 256 || 17 + total > n) return IMG_E_CORRUPT;
        huff_t *h = tc ? &j->ac[th] : &j->dc[th];
        memset(h, 0, sizeof(*h));
        memcpy(h->vals, s + 17, total);
        int code = 0, kk = 0;
        for (int l = 1; l <= 16; l++) {
            int cnt = bits[l - 1];
            h->valptr[l] = kk;
            h->mincode[l] = code;
            if (l <= 9) {
                for (int i = 0; i < cnt; i++) {
                    int span = 1 << (9 - l), base = (code + i) << (9 - l);
                    if (base + span > 512) return IMG_E_CORRUPT;
                    for (int q = 0; q < span; q++) h->fast[base + q] = (uint16_t)((l << 8) | h->vals[kk + i]);
                }
            }
            code += cnt; kk += cnt;
            if (code > (1 << l)) return IMG_E_CORRUPT;      // more codes than the length allows
            h->maxcode[l] = cnt ? code - 1 : -1;
            code <<= 1;
        }
        h->maxcode[17] = 0x7FFFFFFF;
        h->ok = true;
        s += 17 + total; n -= 17 + total;
    }
    return IMG_OK;
}

static int parse_sof(jpeg_t *j, int m, const uint8_t *s, int n)
{
    if (j->have_frame || n < 6) return IMG_E_CORRUPT;
    if (s[0] != 8) return IMG_E_JPEG_KIND;
    j->h = rd16(s + 1);
    j->w = rd16(s + 3);
    int nc = s[5];
    if (j->w < 1 || j->h < 1) return IMG_E_CORRUPT;
    if (nc != 1 && nc != 3) return IMG_E_JPEG_KIND;             // CMYK and friends
    if (n < 6 + 3 * nc) return IMG_E_CORRUPT;
    j->ncomp = nc;
    j->prog = (m == 0xC2);
    j->hmax = j->vmax = 1;
    for (int i = 0; i < nc; i++) {
        comp_t *c = &j->c[i];
        c->id = s[6 + 3 * i]; c->h = s[7 + 3 * i] >> 4; c->v = s[7 + 3 * i] & 15; c->tq = s[8 + 3 * i];
        if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4 || c->tq > 3) return IMG_E_CORRUPT;
        if (nc == 1) c->h = c->v = 1;                          // a lone component is one block per MCU whatever it says
        if (c->h > j->hmax) j->hmax = c->h;
        if (c->v > j->vmax) j->vmax = c->v;
    }
    if ((uint64_t)j->w * j->h > 100000000u) return IMG_E_TOO_BIG;
    j->mcux = (j->w + 8 * j->hmax - 1) / (8 * j->hmax);
    j->mcuy = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
    for (int i = 0; i < nc; i++) {
        comp_t *c = &j->c[i];
        c->bw = j->mcux * c->h; c->bh = j->mcuy * c->v;
        c->cw = (((j->w * c->h + j->hmax - 1) / j->hmax) + 7) / 8;
        c->ch = (((j->h * c->v + j->vmax - 1) / j->vmax) + 7) / 8;
    }
    if (nc == 3) j->rgb_direct = j->adobe == 0 || (j->c[0].id == 'R' && j->c[1].id == 'G' && j->c[2].id == 'B');
    j->have_frame = true;
    return IMG_OK;
}

static int parse_sos(jpeg_t *j, const uint8_t *s, int n, scan_t *sc)
{
    if (!j->have_frame || n < 1) return IMG_E_CORRUPT;
    int ns = s[0];
    if (ns < 1 || ns > j->ncomp || n < 1 + 2 * ns + 3) return IMG_E_CORRUPT;
    sc->ns = ns;
    for (int i = 0; i < ns; i++) {
        comp_t *c = NULL;
        for (int q = 0; q < j->ncomp; q++) if (j->c[q].id == s[1 + 2 * i]) c = &j->c[q];
        if (!c) return IMG_E_CORRUPT;
        c->td = s[2 + 2 * i] >> 4; c->ta = s[2 + 2 * i] & 15;
        if (c->td > 3 || c->ta > 3) return IMG_E_CORRUPT;
        sc->c[i] = c;
        if (!c->qset) {
            if (!j->qt_ok[c->tq]) return IMG_E_CORRUPT;
            memcpy(c->q, j->qt[c->tq], sizeof(c->q));
            c->qset = true;
        }
    }
    sc->ss = s[1 + 2 * ns]; sc->se = s[2 + 2 * ns]; sc->ah = s[3 + 2 * ns] >> 4; sc->al = s[3 + 2 * ns] & 15;
    if (!j->prog) { sc->ss = 0; sc->se = 63; sc->ah = sc->al = 0; }
    else {
        if (sc->ss > sc->se || sc->se > 63 || sc->al > 13 || sc->ah > 13) return IMG_E_CORRUPT;
        if (sc->ss == 0 && sc->se != 0) return IMG_E_CORRUPT;
        if (sc->ss > 0 && ns != 1) return IMG_E_CORRUPT;
    }
    return IMG_OK;
}

// Handles the marker m whose segment starts at pos. Returns 0, 1 (a scan header was read: entropy data follows) or an error.
static int do_segment(jpeg_t *j, int m, scan_t *sc)
{
    if (j->pos + 2 > j->n) return IMG_E_CORRUPT;
    int len = rd16(j->d + j->pos);
    if (len < 2 || j->pos + len > j->n) return IMG_E_CORRUPT;
    const uint8_t *s = j->d + j->pos + 2;
    int sl = len - 2, rc = IMG_OK;
    j->pos += len;
    switch (m) {
    case 0xDB: rc = parse_dqt(j, s, sl); break;
    case 0xC4: rc = parse_dht(j, s, sl); break;
    case 0xDD: if (sl >= 2) j->restart = rd16(s); break;
    case 0xEE: if (sl >= 12 && !memcmp(s, "Adobe", 5)) j->adobe = s[11]; break;
    case 0xC0: case 0xC1: case 0xC2: rc = parse_sof(j, m, s, sl); break;
    case 0xC3: case 0xC5: case 0xC6: case 0xC7: case 0xC9: case 0xCA: case 0xCB: case 0xCD: case 0xCE: case 0xCF:
        rc = IMG_E_JPEG_KIND; break;
    case 0xDA: rc = parse_sos(j, s, sl, sc); return rc == IMG_OK ? 1 : rc;
    default: break;                                   // APPn, COM, ...: skipped
    }
    return rc;
}

int jpeg_is(const uint8_t *d, size_t n) { return n >= 4 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF; }

int jpeg_open(const uint8_t *d, size_t n, jpeg_t **out, jpeg_info_t *info)
{
    *out = NULL;
    if (!jpeg_is(d, n)) return IMG_E_FORMAT;
    jpeg_t *j = BIG_CALLOC(sizeof(jpeg_t));
    if (!j) return IMG_E_MEMORY;
    j->d = d; j->n = n; j->pos = 2; j->adobe = -1;
    int rc = IMG_E_CORRUPT;
    for (;;) {
        int m = find_marker(j);
        if (m < 0 || m == 0xD9) break;
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;
        size_t mpos = j->pos - 2;
        scan_t sc;
        int r = do_segment(j, m, &sc);
        if (r < 0) { rc = r; break; }
        if (r == 1) { j->pos = mpos; rc = IMG_OK; break; }      // first scan: decoding restarts from its marker
    }
    if (rc != IMG_OK) { free(j); return rc; }
    info->w = j->w; info->h = j->h; info->ncomp = j->ncomp; info->progressive = j->prog;
    *out = j;
    return IMG_OK;
}

void jpeg_close(jpeg_t *j) { free(j); }

size_t jpeg_coef_bytes(const jpeg_t *j, int k)
{
    if (!j->prog) return 0;
    size_t t = 0;
    for (int i = 0; i < j->ncomp; i++) t += (size_t)j->c[i].bw * j->c[i].bh * ((size_t)k * k * 2 + 8);
    return t;
}

// -------------------------------------------------------------------------------------------------------- IDCT

#define f2f(x) ((int)(((x) * 4096 + 0.5)))
#define fsh(x) ((x) * 4096)
#define IDCT_1D(s0, s1, s2, s3, s4, s5, s6, s7) \
    int t0, t1, t2, t3, p1, p2, p3, p4, p5, x0, x1, x2, x3; \
    p2 = s2; p3 = s6; \
    p1 = (p2 + p3) * f2f(0.5411961f); \
    t2 = p1 + p3 * f2f(-1.847759065f); \
    t3 = p1 + p2 * f2f(0.765366865f); \
    p2 = s0; p3 = s4; \
    t0 = fsh(p2 + p3); \
    t1 = fsh(p2 - p3); \
    x0 = t0 + t3; x3 = t0 - t3; x1 = t1 + t2; x2 = t1 - t2; \
    t0 = s7; t1 = s5; t2 = s3; t3 = s1; \
    p3 = t0 + t2; p4 = t1 + t3; p1 = t0 + t3; p2 = t1 + t2; \
    p5 = (p3 + p4) * f2f(1.175875602f); \
    t0 = t0 * f2f(0.298631336f); \
    t1 = t1 * f2f(2.053119869f); \
    t2 = t2 * f2f(3.072711026f); \
    t3 = t3 * f2f(1.501321110f); \
    p1 = p5 + p1 * f2f(-0.899976223f); \
    p2 = p5 + p2 * f2f(-2.562915447f); \
    p3 = p3 * f2f(-1.961570560f); \
    p4 = p4 * f2f(-0.390180644f); \
    t3 += p1 + p4; t2 += p2 + p3; t1 += p2 + p4; t0 += p1 + p3;

// d: 64 dequantised coefficients in natural order (row-major, row = vertical frequency).
static void idct8(uint8_t *out, int stride, const int *d)
{
    int v[64], *vp = v;
    const int *dp = d;
    for (int i = 0; i < 8; i++, dp++, vp++) {
        if (dp[8] == 0 && dp[16] == 0 && dp[24] == 0 && dp[32] == 0 && dp[40] == 0 && dp[48] == 0 && dp[56] == 0) {
            int dc = dp[0] * 4;
            vp[0] = vp[8] = vp[16] = vp[24] = vp[32] = vp[40] = vp[48] = vp[56] = dc;
        } else {
            IDCT_1D(dp[0], dp[8], dp[16], dp[24], dp[32], dp[40], dp[48], dp[56])
            x0 += 512; x1 += 512; x2 += 512; x3 += 512;
            vp[0] = (x0 + t3) >> 10; vp[56] = (x0 - t3) >> 10;
            vp[8] = (x1 + t2) >> 10; vp[48] = (x1 - t2) >> 10;
            vp[16] = (x2 + t1) >> 10; vp[40] = (x2 - t1) >> 10;
            vp[24] = (x3 + t0) >> 10; vp[32] = (x3 - t0) >> 10;
        }
    }
    vp = v;
    for (int i = 0; i < 8; i++, vp += 8, out += stride) {
        IDCT_1D(vp[0], vp[1], vp[2], vp[3], vp[4], vp[5], vp[6], vp[7])
        x0 += 65536 + (128 << 17); x1 += 65536 + (128 << 17); x2 += 65536 + (128 << 17); x3 += 65536 + (128 << 17);
        out[0] = (uint8_t)clamp8((x0 + t3) >> 17); out[7] = (uint8_t)clamp8((x0 - t3) >> 17);
        out[1] = (uint8_t)clamp8((x1 + t2) >> 17); out[6] = (uint8_t)clamp8((x1 - t2) >> 17);
        out[2] = (uint8_t)clamp8((x2 + t1) >> 17); out[5] = (uint8_t)clamp8((x2 - t1) >> 17);
        out[3] = (uint8_t)clamp8((x3 + t0) >> 17); out[4] = (uint8_t)clamp8((x3 - t0) >> 17);
    }
}

// k x k outputs from the k x k lowest frequencies: m[x * k + u] = sqrt(k / 8) * a(u) * cos((2x + 1) u pi / 2k), times 4096.
static const int16_t s_m2[4] = {1448, 1448, 1448, -1448};
static const int16_t s_m4[16] = {1448, 1892, 1448, 784, 1448, 784, -1448, -1892, 1448, -784, -1448, 1892, 1448, -1892, 1448, -784};

static void idct_small(uint8_t *out, int stride, const int *d, int k)
{
    const int16_t *m = k == 2 ? s_m2 : s_m4;
    int tmp[16];
    for (int v = 0; v < k; v++)
        for (int x = 0; x < k; x++) {
            int s = 0;
            for (int u = 0; u < k; u++) s += m[x * k + u] * d[v * 8 + u];
            tmp[v * k + x] = s >> 12;
        }
    for (int y = 0; y < k; y++)
        for (int x = 0; x < k; x++) {
            int s = 0;
            for (int v = 0; v < k; v++) s += m[y * k + v] * tmp[v * k + x];
            out[y * stride + x] = (uint8_t)clamp8(((s + 2048) >> 12) + 128);
        }
}

// One block at scale k/8. blk: 64 dequantised coefficients, natural order.
static void idct_block(uint8_t *out, int stride, const int *blk, int k, bool dc_only)
{
    if (!dc_only && k < 8) {                            // only the k x k lowest frequencies count at this scale
        dc_only = true;
        for (int v = 0; v < k && dc_only; v++)
            for (int u = (v ? 0 : 1); u < k; u++) if (blk[v * 8 + u]) { dc_only = false; break; }
    }
    if (dc_only || k == 1) {
        uint8_t v = (uint8_t)clamp8(((blk[0] + 4) >> 3) + 128);
        for (int y = 0; y < k; y++) memset(out + y * stride, v, k);
    } else if (k == 8) idct8(out, stride, blk);
    else idct_small(out, stride, blk, k);
}

// ----------------------------------------------------------------------------------------------- baseline blocks

static void block_seq(jpeg_t *j, comp_t *c, int *blk, bool *dc_only)
{
    const huff_t *hd = &j->dc[c->td], *ha = &j->ac[c->ta];
    memset(blk, 0, 64 * sizeof(int));
    *dc_only = true;
    int t = huff_decode(j, hd);
    if (t < 0) return;
    int diff = t ? extend(getbits(j, t), t) : 0;
    c->pred = clamp16(c->pred + diff);
    blk[0] = clampc(c->pred * (int)c->q[0]);
    for (int k = 1; k < 64;) {
        int rs = huff_decode(j, ha);
        if (rs < 0) return;
        int s = rs & 15, r = rs >> 4;
        if (s == 0) {
            if (r != 15) break;
            k += 16;
            continue;
        }
        k += r;
        if (k > 63) break;
        blk[zig[k]] = clampc(extend(getbits(j, s), s) * (int)c->q[zig[k]]);
        *dc_only = false;
        k++;
    }
}

// --------------------------------------------------------------------------------------------- progressive blocks

static inline void store_coef(jpeg_t *j, comp_t *c, int blk, int nat, int val)
{
    int kk = j->k, u = nat & 7, v = nat >> 3;
    c->nz[blk] |= 1ull << nat;
    if (u < kk && v < kk) c->coef[(size_t)blk * kk * kk + v * kk + u] = (int16_t)clamp16(val);
}

static void pblock_dc_first(jpeg_t *j, const scan_t *s, comp_t *c, int blk)
{
    int t = huff_decode(j, &j->dc[c->td]);
    if (t < 0) return;
    int diff = t ? extend(getbits(j, t), t) : 0;
    c->pred = clamp16(c->pred + diff);
    c->coef[(size_t)blk * j->k * j->k] = (int16_t)clamp16(c->pred * (1 << s->al));
}

static void pblock_dc_refine(jpeg_t *j, const scan_t *s, comp_t *c, int blk)
{
    if (getbits(j, 1)) c->coef[(size_t)blk * j->k * j->k] |= (int16_t)(1 << s->al);
}

static void pblock_ac_first(jpeg_t *j, const scan_t *s, comp_t *c, int blk)
{
    if (j->eobrun > 0) { j->eobrun--; return; }
    const huff_t *ha = &j->ac[c->ta];
    for (int k = s->ss; k <= s->se; k++) {
        int rs = huff_decode(j, ha);
        if (rs < 0) return;
        int r = rs >> 4, sz = rs & 15;
        if (sz) {
            k += r;
            if (k > 63) return;
            int v = extend(getbits(j, sz), sz);
            store_coef(j, c, blk, zig[k], v * (1 << s->al));
        } else if (r == 15) k += 15;
        else {
            j->eobrun = (1 << r) - 1;
            if (r) j->eobrun += getbits(j, r);
            return;
        }
    }
}

static inline void refine_one(jpeg_t *j, comp_t *c, int blk, int nat, int p1, int m1)
{
    int kk = j->k, u = nat & 7, v = nat >> 3;
    if (u >= kk || v >= kk) return;                    // not stored: the bit is read, nothing else to do
    int16_t *cp = &c->coef[(size_t)blk * kk * kk + v * kk + u];
    if ((*cp & p1) == 0) *cp = (int16_t)clamp16(*cp >= 0 ? *cp + p1 : *cp + m1);
}

static void pblock_ac_refine(jpeg_t *j, const scan_t *s, comp_t *c, int blk)
{
    int p1 = 1 << s->al, m1 = -(1 << s->al);
    const huff_t *ha = &j->ac[c->ta];
    uint64_t *nz = &c->nz[blk];
    int k = s->ss;
    if (j->eobrun == 0) {
        for (; k <= s->se; k++) {
            int rs = huff_decode(j, ha);
            if (rs < 0) return;
            int r = rs >> 4, sz = rs & 15, val = 0;
            if (sz) val = getbits(j, 1) ? p1 : m1;
            else if (r != 15) {
                j->eobrun = 1 << r;
                if (r) j->eobrun += getbits(j, r);
                break;
            }
            // pass over the coefficients that are already non-zero (each gives a correction bit) and r that are zero
            do {
                int nat = zig[k];
                if ((*nz >> nat) & 1) {
                    if (getbits(j, 1)) refine_one(j, c, blk, nat, p1, m1);
                } else if (--r < 0) break;
                k++;
            } while (k <= s->se);
            if (val && k <= s->se) store_coef(j, c, blk, zig[k], val);
        }
    }
    if (j->eobrun > 0) {
        for (; k <= s->se; k++) {
            int nat = zig[k];
            if (((*nz >> nat) & 1) && getbits(j, 1)) refine_one(j, c, blk, nat, p1, m1);
        }
        j->eobrun--;
    }
}

static void pblock(jpeg_t *j, const scan_t *s, comp_t *c, int blk)
{
    if (s->ss == 0) { if (s->ah == 0) pblock_dc_first(j, s, c, blk); else pblock_dc_refine(j, s, c, blk); }
    else if (s->ah == 0) pblock_ac_first(j, s, c, blk);
    else pblock_ac_refine(j, s, c, blk);
}

// Decodes one progressive scan into the coefficient buffers. Returns -1 if the data ended or is damaged.
static int scan_prog(jpeg_t *j, const scan_t *s)
{
    for (int i = 0; i < s->ns; i++) {
        const comp_t *c = s->c[i];
        if (s->ss == 0 ? (s->ah == 0 && !j->dc[c->td].ok) : !j->ac[c->ta].ok) return -1;
        s->c[i]->pred = 0;
    }
    reset_bits(j);
    j->eobrun = 0;
    j->corrupt = false;
    int total = s->ns == 1 ? s->c[0]->cw * s->c[0]->ch : j->mcux * j->mcuy;
    for (int m = 0; m < total; m++) {
        if (j->restart && m && m % j->restart == 0 && do_restart(j) < 0) return -1;
        if (s->ns == 1) {
            comp_t *c = s->c[0];
            pblock(j, s, c, (m / c->cw) * c->bw + m % c->cw);
        } else {
            int mx = m % j->mcux, my = m / j->mcux;
            for (int i = 0; i < s->ns; i++) {
                comp_t *c = s->c[i];
                for (int by = 0; by < c->v; by++)
                    for (int bx = 0; bx < c->h; bx++) pblock(j, s, c, (my * c->v + by) * c->bw + mx * c->h + bx);
            }
        }
        if (j->starved || j->corrupt) return -1;
    }
    return 0;
}

// ----------------------------------------------------------------------------------------------- output of rows

typedef struct { uint8_t *rgb; int wk, hk; } emit_t;

// Converts the MCU row my (already transformed into the planes) to RGB rows and hands them to the caller.
static int emit_mcu_row(jpeg_t *j, int my, const emit_t *e, jpeg_row_fn cb, void *user)
{
    int rows = j->vmax * j->k, y0 = my * rows, wk = e->wk;
    uint8_t *rgb = e->rgb;
    for (int yy = 0; yy < rows && y0 + yy < e->hk; yy++) {
        if (j->ncomp == 1) {
            const uint8_t *p = j->c[0].plane + (size_t)yy * j->c[0].pw;
            for (int x = 0; x < wk; x++) rgb[3 * x] = rgb[3 * x + 1] = rgb[3 * x + 2] = p[x];
        } else {
            const comp_t *a = &j->c[0], *b = &j->c[1], *c = &j->c[2];
            const uint8_t *pa = a->plane + (size_t)(yy * a->v / j->vmax) * a->pw;
            const uint8_t *pb = b->plane + (size_t)(yy * b->v / j->vmax) * b->pw;
            const uint8_t *pc = c->plane + (size_t)(yy * c->v / j->vmax) * c->pw;
            if (j->rgb_direct) {
                for (int x = 0; x < wk; x++) { rgb[3 * x] = pa[a->xmap[x]]; rgb[3 * x + 1] = pb[b->xmap[x]]; rgb[3 * x + 2] = pc[c->xmap[x]]; }
            } else {
                for (int x = 0; x < wk; x++) {
                    int y = pa[a->xmap[x]], cb_ = pb[b->xmap[x]], cr = pc[c->xmap[x]];
                    rgb[3 * x] = (uint8_t)clamp8(y + j->cr_r[cr]);
                    rgb[3 * x + 1] = (uint8_t)clamp8(y + ((j->cb_g[cb_] + j->cr_g[cr]) >> 16));
                    rgb[3 * x + 2] = (uint8_t)clamp8(y + j->cb_b[cb_]);
                }
            }
        }
        if (cb(user, y0 + yy, rgb)) return 1;
    }
    return 0;
}

static int decode_baseline(jpeg_t *j, const emit_t *e, jpeg_row_fn cb, void *user, int *trunc)
{
    int m = find_marker(j);
    scan_t sc;
    if (m != 0xDA || do_segment(j, m, &sc) != 1) return IMG_E_CORRUPT;
    if (sc.ns != j->ncomp) return IMG_E_JPEG_KIND;                // several non-interleaved scans in a sequential file
    for (int i = 0; i < j->ncomp; i++) {
        comp_t *c = sc.c[i];
        if (!j->dc[c->td].ok || !j->ac[c->ta].ok) return IMG_E_CORRUPT;
        c->pred = 0;
    }
    reset_bits(j);
    j->corrupt = false;
    int k = j->k;
    int blk[64];
    for (int my = 0; my < j->mcuy; my++) {
        for (int mx = 0; mx < j->mcux; mx++) {
            int idx = my * j->mcux + mx;
            if (j->restart && idx && idx % j->restart == 0 && do_restart(j) < 0) { *trunc = 1; return my ? IMG_OK : IMG_E_CORRUPT; }
            for (int i = 0; i < j->ncomp; i++) {
                comp_t *c = &j->c[i];
                for (int by = 0; by < c->v; by++)
                    for (int bx = 0; bx < c->h; bx++) {
                        bool dc_only;
                        block_seq(j, c, blk, &dc_only);
                        idct_block(c->plane + (size_t)(by * k) * c->pw + (size_t)(mx * c->h + bx) * k, c->pw, blk, k, dc_only);
                    }
            }
            if (j->starved || j->corrupt) { *trunc = 1; return my ? IMG_OK : IMG_E_CORRUPT; }
        }
        if (emit_mcu_row(j, my, e, cb, user)) return IMG_OK;
    }
    return IMG_OK;
}

static int decode_progressive(jpeg_t *j, const emit_t *e, jpeg_row_fn cb, void *user, int *trunc)
{
    int k = j->k;
    for (int i = 0; i < j->ncomp; i++) {
        comp_t *c = &j->c[i];
        c->coef = BIG_CALLOC((size_t)c->bw * c->bh * k * k * 2);
        c->nz = BIG_CALLOC((size_t)c->bw * c->bh * 8);
        if (!c->coef || !c->nz) return IMG_E_MEMORY;
    }
    bool any = false;
    for (;;) {
        int m = find_marker(j);
        if (m < 0) { *trunc = 1; break; }
        if (m == 0xD9) break;
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;
        scan_t sc;
        int r = do_segment(j, m, &sc);
        if (r < 0) { *trunc = 1; break; }
        if (r == 1) {
            any = true;
            if (scan_prog(j, &sc) < 0) { *trunc = 1; break; }
        }
    }
    if (!any) return IMG_E_CORRUPT;
    int blk[64];
    for (int my = 0; my < j->mcuy; my++) {
        for (int i = 0; i < j->ncomp; i++) {
            comp_t *c = &j->c[i];
            for (int by = 0; by < c->v; by++)
                for (int bx = 0; bx < c->bw; bx++) {
                    size_t b = (size_t)(my * c->v + by) * c->bw + bx;
                    const int16_t *cf = c->coef + b * k * k;
                    memset(blk, 0, sizeof(blk));
                    bool dc_only = true;
                    for (int v = 0; v < k; v++)
                        for (int u = 0; u < k; u++) {
                            int val = cf[v * k + u];
                            if (val) { blk[v * 8 + u] = clampc(val * (int)c->q[v * 8 + u]); if (u || v) dc_only = false; }
                        }
                    idct_block(c->plane + (size_t)(by * k) * c->pw + (size_t)bx * k, c->pw, blk, k, dc_only);
                }
        }
        if (emit_mcu_row(j, my, e, cb, user)) break;
    }
    return IMG_OK;
}

int jpeg_decode(jpeg_t *j, int k, jpeg_row_fn cb, void *user, int *truncated)
{
    *truncated = 0;
    if (k != 1 && k != 2 && k != 4 && k != 8) return IMG_E_UNSUPPORTED;
    j->k = k;
    emit_t e = {NULL, (j->w * k + 7) / 8, (j->h * k + 7) / 8};
    for (int i = 0; i < 256; i++) {
        j->cr_r[i] = (91881 * (i - 128) + 32768) >> 16;
        j->cb_b[i] = (116130 * (i - 128) + 32768) >> 16;
        j->cr_g[i] = -46802 * (i - 128);
        j->cb_g[i] = -22554 * (i - 128) + 32768;
    }
    int rc = IMG_E_MEMORY;
    e.rgb = BIG_ALLOC((size_t)e.wk * 3);
    if (!e.rgb) goto done;
    for (int i = 0; i < j->ncomp; i++) {
        comp_t *c = &j->c[i];
        c->pw = c->bw * k;
        c->plane = BIG_CALLOC((size_t)c->pw * c->v * k);
        c->xmap = BIG_ALLOC((size_t)e.wk * sizeof(uint16_t));
        if (!c->plane || !c->xmap) goto done;
        for (int x = 0; x < e.wk; x++) c->xmap[x] = (uint16_t)(x * c->h / j->hmax);
    }
    rc = j->prog ? decode_progressive(j, &e, cb, user, truncated) : decode_baseline(j, &e, cb, user, truncated);
done:
    for (int i = 0; i < j->ncomp; i++) {
        comp_t *c = &j->c[i];
        free(c->plane); free(c->xmap); free(c->coef); free(c->nz);
        c->plane = NULL; c->xmap = NULL; c->coef = NULL; c->nz = NULL;
    }
    free(e.rgb);
    return rc;
}

// ------------------------------------------------------------------------------- img_decode() for a JPEG

#define RGB222_(r, g, b) ((uint8_t)((((b) & 3) << 4) | (((g) & 3) << 2) | ((r) & 3)))
static const uint8_t s_bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

static inline int q2(int v, int x, int y)
{
    v += (s_bayer[y & 3][x & 3] * 85) / 16 - 40;
    if (v < 0) v = 0;
    v = (v + 42) / 85;
    return v > 3 ? 3 : v;
}

typedef struct {
    int sw, sh, dw, dh;
    uint32_t *sum, *cnt;
    uint8_t *out;
    int pend_dy, pend_rows;
} red_t;

static void red_flush(red_t *r)
{
    if (!r->pend_rows) return;
    uint8_t *o = r->out + (size_t)r->pend_dy * r->dw;
    for (int x = 0; x < r->dw; x++) {
        uint32_t n = r->cnt[x] ? r->cnt[x] : 1;
        int R = (int)(r->sum[x * 3] / n), G = (int)(r->sum[x * 3 + 1] / n), B = (int)(r->sum[x * 3 + 2] / n);
        o[x] = RGB222_(q2(R, x, r->pend_dy), q2(G, x, r->pend_dy), q2(B, x, r->pend_dy));
    }
    memset(r->sum, 0, (size_t)r->dw * 3 * sizeof(uint32_t));
    memset(r->cnt, 0, (size_t)r->dw * sizeof(uint32_t));
    r->pend_rows = 0;
}

static int red_row(void *user, int y, const uint8_t *rgb)
{
    red_t *r = user;
    int dy = (int)(((int64_t)y * r->dh) / r->sh);
    if (r->pend_rows && dy != r->pend_dy) red_flush(r);
    r->pend_dy = dy;
    r->pend_rows++;
    int dx = 0, e = 0;
    for (int x = 0; x < r->sw; x++) {
        r->sum[dx * 3] += rgb[x * 3]; r->sum[dx * 3 + 1] += rgb[x * 3 + 1]; r->sum[dx * 3 + 2] += rgb[x * 3 + 2];
        r->cnt[dx]++;
        e += r->dw;
        if (e >= r->sw) { e -= r->sw; dx++; }
    }
    return 0;
}

int jpeg_to_img(const uint8_t *data, size_t len, int max_w, int max_h, uint32_t bg, img_t *out)
{
    memset(out, 0, sizeof(*out));
    jpeg_t *j;
    jpeg_info_t in;
    int rc = jpeg_open(data, len, &j, &in);
    if (rc != IMG_OK) return rc;
    int dw = in.w, dh = in.h;
    if (dw > max_w || dh > max_h) {
        int64_t sw = (int64_t)max_w * 65536 / in.w, sh = (int64_t)max_h * 65536 / in.h;
        int64_t s = sw < sh ? sw : sh;
        dw = (int)((int64_t)in.w * s / 65536); dh = (int)((int64_t)in.h * s / 65536);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
    }
    // the smallest scale that still has at least as many pixels as the result, then a smaller one if memory is short
    int k = 8;
    static const int ks[3] = {1, 2, 4};
    for (int i = 0; i < 3; i++) if ((in.w * ks[i] + 7) / 8 >= dw && (in.h * ks[i] + 7) / 8 >= dh) { k = ks[i]; break; }
    while (k > 1 && jpeg_coef_bytes(j, k) > COEF_BUDGET) k >>= 1;
    if (jpeg_coef_bytes(j, k) > COEF_BUDGET) { jpeg_close(j); return IMG_E_TOO_BIG; }
    // if memory forced a smaller scale than wanted, the result is smaller too (the reducer never enlarges)
    if (dw > (in.w * k + 7) / 8) dw = (in.w * k + 7) / 8;
    if (dh > (in.h * k + 7) / 8) dh = (in.h * k + 7) / 8;

    red_t r = {(in.w * k + 7) / 8, (in.h * k + 7) / 8, dw, dh, NULL, NULL, NULL, 0, 0};
    r.sum = BIG_CALLOC((size_t)dw * 3 * sizeof(uint32_t));
    r.cnt = BIG_CALLOC((size_t)dw * sizeof(uint32_t));
    r.out = BIG_ALLOC((size_t)dw * dh);
    if (!r.sum || !r.cnt || !r.out) { free(r.sum); free(r.cnt); free(r.out); jpeg_close(j); return IMG_E_MEMORY; }
    memset(r.out, RGB222_(((bg >> 16) & 255) / 85, ((bg >> 8) & 255) / 85, (bg & 255) / 85), (size_t)dw * dh);
    int trunc = 0;
    rc = jpeg_decode(j, k, red_row, &r, &trunc);
    jpeg_close(j);
    red_flush(&r);
    free(r.sum); free(r.cnt);
    if (rc != IMG_OK) { free(r.out); return rc; }
    out->px = r.out; out->w = dw; out->h = dh; out->src_w = in.w; out->src_h = in.h; out->truncated = trunc;
    return IMG_OK;
}
