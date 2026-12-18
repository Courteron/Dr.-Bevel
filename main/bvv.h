// Bevel video (.bvv): parsing and decoding. Plain C with no OS calls, so tools/tests/bvv_host.c can run it on a PC.
// Format (little endian), see docs/VIDEO.md:
//   header (32 bytes) | frames ... | index: frame_count + 1 u32 entries
//   index entry i = file offset of frame i, bit 31 set for a key frame; the last entry is where the frames end.
//   One pixel = one byte in the screen format RGB222: (B << 4) | (G << 2) | R. A frame is a list of tokens:
//   token = op << 6 | n; count = n + 1 (n < 63) or 64 + u16 (n == 63); op 0 = LITERAL (count bytes follow),
//   op 1 = SKIP (count pixels stay as in the previous frame; not allowed in a key frame), op 2 = RUN (one byte follows).
#pragma once
#include <stdint.h>
#include <stddef.h>

#define BVV_HEADER_SIZE 32
#define BVV_KEY_FLAG    0x80000000u
#define BVV_OFFSET_MASK 0x7FFFFFFFu

typedef struct {
    uint16_t w, h;
    uint16_t fps_num, fps_den;
    uint32_t frames;
    uint32_t index_off;
    uint32_t max_frame;     // size in bytes of the biggest frame
    uint32_t key_interval;  // frames between key frames (informational)
} bvv_info_t;

enum { BVV_OK = 0, BVV_E_FORMAT = -1, BVV_E_CORRUPT = -2 };

// Reads the 32-byte header. Returns BVV_OK or a negative code.
int bvv_parse_header(const uint8_t *hdr, size_t n, bvv_info_t *out);
// Checks the index (frames + 1 entries) against the header and the file size.
int bvv_check_index(const bvv_info_t *info, const uint32_t *index, uint64_t file_size);
// Decodes one frame into fb (npix = w * h bytes). Key frames must cover every pixel. Returns BVV_OK or BVV_E_CORRUPT.
int bvv_decode(const uint8_t *src, size_t n, uint8_t *fb, size_t npix, int is_key);
// Frame period in milliseconds for frame number i (exact: no drift over a long video).
uint32_t bvv_frame_ms(const bvv_info_t *info, uint32_t i);
