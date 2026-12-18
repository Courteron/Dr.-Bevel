// Picture decoding for the system (browser, image viewer): PNG and JPEG. img_decode() is the single entry point,
// so another format (GIF...) is one more branch there.
#pragma once
#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint8_t *px;            // w*h pixels, RGB222 (the screen format), allocated with heap_caps (PSRAM): free() it
    int w, h;               // size of the decoded (possibly reduced) picture
    int src_w, src_h;       // size of the picture in the file
    int truncated;          // 1 if the file ended early: the missing rows are left blank
} img_t;

enum { IMG_OK = 0, IMG_E_FORMAT = -1, IMG_E_CORRUPT = -2, IMG_E_UNSUPPORTED = -3, IMG_E_MEMORY = -4,
       IMG_E_TOO_BIG = -5, IMG_E_JPEG_KIND = -6 };

int  img_is_png(const uint8_t *d, size_t n);
int  img_is_jpeg(const uint8_t *d, size_t n);
int  img_is_image(const uint8_t *d, size_t n);   // PNG or JPEG: a picture img_decode() may be able to show
// Decodes a picture, reducing it (never enlarging it) so that it fits in max_w x max_h. bg = 0xRRGGBB: what
// transparent pixels are blended with. Returns IMG_OK or a negative IMG_E_* code.
int  img_decode(const uint8_t *data, size_t len, int max_w, int max_h, uint32_t bg, img_t *out);
const char *img_error_text(int code);
