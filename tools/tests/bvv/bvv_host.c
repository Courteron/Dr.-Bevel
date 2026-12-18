// Host-side check of main/bvv.c: decodes a .bvv file and writes every decoded frame (w*h bytes each) to a raw file.
//   gcc -O2 -I main -o bvv_host tools/tests/bvv/bvv_host.c main/bvv.c && ./bvv_host in.bvv out.raw
#include <stdio.h>
#include <stdlib.h>
#include "bvv.h"

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: bvv_host in.bvv out.raw\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t hdr[BVV_HEADER_SIZE];
    bvv_info_t in;
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || bvv_parse_header(hdr, sizeof(hdr), &in)) { fprintf(stderr, "bad header\n"); return 1; }
    uint32_t *ix = malloc(4ull * (in.frames + 1));
    fseek(f, in.index_off, SEEK_SET);
    if (fread(ix, 4, in.frames + 1, f) != in.frames + 1) { fprintf(stderr, "short index\n"); return 1; }
    if (bvv_check_index(&in, ix, size)) { fprintf(stderr, "bad index\n"); return 1; }
    size_t npix = (size_t)in.w * in.h;
    uint8_t *fb = calloc(1, npix), *buf = malloc(in.max_frame);
    FILE *o = fopen(argv[2], "wb");
    for (uint32_t i = 0; i < in.frames; i++) {
        uint32_t a = ix[i] & BVV_OFFSET_MASK, b = ix[i + 1] & BVV_OFFSET_MASK;
        fseek(f, a, SEEK_SET);
        if (fread(buf, 1, b - a, f) != b - a) { fprintf(stderr, "short frame %u\n", i); return 1; }
        if (bvv_decode(buf, b - a, fb, npix, (ix[i] & BVV_KEY_FLAG) != 0)) { fprintf(stderr, "corrupt frame %u\n", i); return 1; }
        fwrite(fb, 1, npix, o);
    }
    fclose(o);
    fclose(f);
    printf("%ux%u, %u frames, %u/%u fps, frame 0 at %u ms, last at %u ms\n", in.w, in.h, in.frames, in.fps_num, in.fps_den,
           bvv_frame_ms(&in, 0), bvv_frame_ms(&in, in.frames - 1));
    free(fb); free(buf); free(ix);
    return 0;
}
