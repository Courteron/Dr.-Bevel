// Host-side driver for main/jpeg.c.
//   gcc -O1 -g -fsanitize=address,undefined -DIMG_HOST -I../../../main jpeg_host.c ../../../main/jpeg.c -o jpeg_host
//   jpeg_host raw  in.jpg K out.rgb        decodes at scale K/8 and writes the RGB rows (ceil(w*K/8) x ceil(h*K/8) x 3)
//   jpeg_host img  in.jpg MAXW MAXH out.px decodes through jpeg_to_img(): the RGB222 picture, one byte per pixel
// Prints: "<out_w> <out_h> <src_w> <src_h> <truncated>" or "error <code>".
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jpeg.h"

typedef struct { uint8_t *buf; int wk; } sink_t;
static int row_cb(void *u, int y, const uint8_t *rgb)
{
    sink_t *s = u;
    memcpy(s->buf + (size_t)y * s->wk * 3, rgb, (size_t)s->wk * 3);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 5) { fprintf(stderr, "usage: see the header of this file\n"); return 2; }
    FILE *f = fopen(argv[2], "rb");
    if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc(n + 1);
    if (fread(d, 1, n, f) != (size_t)n) return 2;
    fclose(f);
    if (!strcmp(argv[1], "raw")) {
        int k = atoi(argv[3]);
        jpeg_t *j; jpeg_info_t in;
        int rc = jpeg_open(d, n, &j, &in);
        if (rc) { printf("error %d\n", rc); free(d); return 1; }
        sink_t s = {NULL, (in.w * k + 7) / 8};
        int hk = (in.h * k + 7) / 8;
        s.buf = calloc((size_t)s.wk * hk * 3, 1);
        int trunc;
        rc = jpeg_decode(j, k, row_cb, &s, &trunc);
        if (rc) { printf("error %d\n", rc); free(s.buf); jpeg_close(j); free(d); return 1; }
        FILE *o = fopen(argv[5-1], "wb"); fwrite(s.buf, 1, (size_t)s.wk * hk * 3, o); fclose(o);
        printf("%d %d %d %d %d\n", s.wk, hk, in.w, in.h, trunc);
        free(s.buf); jpeg_close(j);
    } else {
        if (argc < 6) return 2;
        img_t im;
        int rc = jpeg_to_img(d, n, atoi(argv[3]), atoi(argv[4]), 0xFFFFFF, &im);
        if (rc) { printf("error %d\n", rc); free(d); return 1; }
        FILE *o = fopen(argv[5], "wb"); fwrite(im.px, 1, (size_t)im.w * im.h, o); fclose(o);
        printf("%d %d %d %d %d\n", im.w, im.h, im.src_w, im.src_h, im.truncated);
        free(im.px);
    }
    free(d);
    return 0;
}
