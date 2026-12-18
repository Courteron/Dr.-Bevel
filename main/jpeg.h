// JPEG decoder (baseline and progressive, 8-bit, grey or YCbCr). Decodes at a reduced scale (1/8, 1/4, 1/2 or 1/1) so a
// thumbnail never needs the full-size picture in memory. Plain C: tools/tests/jpeg builds it on a PC.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "png.h"

typedef struct jpeg jpeg_t;
typedef struct { int w, h, ncomp, progressive; } jpeg_info_t;

// Receives the decoded picture one row at a time, top to bottom: rgb = width * 3 bytes (R, G, B), width = ceil(w * k / 8).
// Return non-zero to stop the decoding.
typedef int (*jpeg_row_fn)(void *user, int y, const uint8_t *rgb);

int  jpeg_is(const uint8_t *d, size_t n);
// Reads the headers. Returns IMG_OK or an IMG_E_* code; *out must be released with jpeg_close().
int  jpeg_open(const uint8_t *d, size_t n, jpeg_t **out, jpeg_info_t *info);
void jpeg_close(jpeg_t *j);
// Memory (bytes) the coefficient buffers need to decode at scale k/8: 0 for a baseline JPEG, which streams.
size_t jpeg_coef_bytes(const jpeg_t *j, int k);
// k = 1, 2, 4 or 8. Returns IMG_OK, or an IMG_E_* code when nothing could be decoded. *truncated = 1 if the data ended
// early (the rows already delivered are good; a progressive file then gives a blurry but complete picture).
int  jpeg_decode(jpeg_t *j, int k, jpeg_row_fn row, void *user, int *truncated);

// img_decode() for a JPEG: reduces the picture to fit max_w x max_h (never enlarges) and dithers it to RGB222.
int  jpeg_to_img(const uint8_t *data, size_t len, int max_w, int max_h, uint32_t bg, img_t *out);
