# Tests of the JPEG decoder

`python tools/tests/jpeg/test_jpeg.py` (Python 3, numpy, Pillow, gcc) builds `main/jpeg.c` with AddressSanitizer and UBSan and checks it
against Pillow/libjpeg: grey, 4:4:4, 4:2:2, 4:2:0, restart intervals, optimised tables, odd sizes (1x1 to 640x480), progressive files, the
reduced scales (1/8, 1/4, 1/2), progressive == baseline for the same coefficients, `jpeg_to_img()` against the reference quantiser, the
small-memory fallback, cut and damaged files (no crash), CMYK refusal.
`jpeg_host.c` is the small driver the test uses; it can also be run by hand on any file (see the header of that file).

`tools/tests/browser/layout_test.c` tests the thumbnail layout and clicks of `app_browser.c`.
