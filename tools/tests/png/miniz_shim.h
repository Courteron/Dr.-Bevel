#pragma once
#include <zlib.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#define TINFL_LZ_DICT_SIZE 32768
enum { TINFL_FLAG_PARSE_ZLIB_HEADER = 1, TINFL_FLAG_HAS_MORE_INPUT = 2 };
enum { TINFL_STATUS_FAILED = -1, TINFL_STATUS_DONE = 0, TINFL_STATUS_NEEDS_MORE_INPUT = 1, TINFL_STATUS_HAS_MORE_OUTPUT = 2 };
typedef struct { z_stream z; int init; } tinfl_decompressor;
#define tinfl_init(r) do { memset(&(r)->z, 0, sizeof((r)->z)); inflateInit(&(r)->z); (r)->init = 1; } while (0)
static int tinfl_decompress(tinfl_decompressor *r, const uint8_t *in, size_t *in_sz, uint8_t *start, uint8_t *next, size_t *out_sz, int flags)
{
    r->z.next_in = (Bytef *)in; r->z.avail_in = (uInt)*in_sz; r->z.next_out = next; r->z.avail_out = (uInt)*out_sz;
    int st = inflate(&r->z, Z_NO_FLUSH);
    *in_sz -= r->z.avail_in; *out_sz -= r->z.avail_out;
    if (st == Z_STREAM_END) return TINFL_STATUS_DONE;
    if (st == Z_OK || st == Z_BUF_ERROR) return r->z.avail_out == 0 ? TINFL_STATUS_HAS_MORE_OUTPUT : TINFL_STATUS_NEEDS_MORE_INPUT;
    return TINFL_STATUS_FAILED;
}
