// Bevel video (.bvv): see bvv.h.
#include <string.h>
#include "bvv.h"

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

int bvv_parse_header(const uint8_t *h, size_t n, bvv_info_t *o)
{
    if (n < BVV_HEADER_SIZE || memcmp(h, "BVV1", 4) != 0) return BVV_E_FORMAT;
    o->w = rd16(h + 4);
    o->h = rd16(h + 6);
    o->fps_num = rd16(h + 8);
    o->fps_den = rd16(h + 10);
    o->frames = rd32(h + 12);
    o->index_off = rd32(h + 16);
    o->max_frame = rd32(h + 20);
    o->key_interval = rd32(h + 24);
    if (!o->w || !o->h || o->w > 1280 || o->h > 960) return BVV_E_FORMAT;
    if (!o->fps_num || !o->fps_den || o->fps_num > 240) return BVV_E_FORMAT;
    if (!o->frames || o->frames > 20u * 1000 * 1000 || o->index_off < BVV_HEADER_SIZE) return BVV_E_FORMAT;
    return BVV_OK;
}

int bvv_check_index(const bvv_info_t *in, const uint32_t *ix, uint64_t file_size)
{
    if ((uint64_t)in->index_off + 4ull * (in->frames + 1) > file_size) return BVV_E_CORRUPT;
    if ((ix[0] & BVV_OFFSET_MASK) != BVV_HEADER_SIZE || !(ix[0] & BVV_KEY_FLAG)) return BVV_E_CORRUPT;
    if (ix[in->frames] != in->index_off) return BVV_E_CORRUPT;
    for (uint32_t i = 0; i < in->frames; i++) {
        uint32_t a = ix[i] & BVV_OFFSET_MASK, b = ix[i + 1] & BVV_OFFSET_MASK;
        if (b <= a || b - a > in->max_frame) return BVV_E_CORRUPT;
    }
    return BVV_OK;
}

int bvv_decode(const uint8_t *s, size_t n, uint8_t *fb, size_t npix, int is_key)
{
    size_t p = 0, o = 0;
    while (o < npix) {
        if (p >= n) return BVV_E_CORRUPT;
        unsigned t = s[p++], op = t >> 6;
        size_t cnt = t & 63;
        if (cnt == 63) {
            if (n - p < 2) return BVV_E_CORRUPT;
            cnt = 64 + (size_t)(s[p] | (s[p + 1] << 8));
            p += 2;
        } else cnt += 1;
        if (cnt > npix - o) return BVV_E_CORRUPT;
        if (op == 0) {
            if (n - p < cnt) return BVV_E_CORRUPT;
            memcpy(fb + o, s + p, cnt);
            p += cnt;
        } else if (op == 1) {
            if (is_key) return BVV_E_CORRUPT;
        } else if (op == 2) {
            if (p >= n) return BVV_E_CORRUPT;
            memset(fb + o, s[p++], cnt);
        } else return BVV_E_CORRUPT;
        o += cnt;
    }
    return p == n ? BVV_OK : BVV_E_CORRUPT;
}

uint32_t bvv_frame_ms(const bvv_info_t *in, uint32_t i)
{
    return (uint32_t)(((uint64_t)i * 1000u * in->fps_den) / in->fps_num);
}
