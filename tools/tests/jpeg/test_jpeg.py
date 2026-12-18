#!/usr/bin/env python3
"""Tests of the JPEG decoder (main/jpeg.c) against Pillow / libjpeg. Needs gcc, numpy, Pillow.
Run: python tools/tests/jpeg/test_jpeg.py"""
import io
import os
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=0")
fails = 0


def check(cond, msg):
    global fails
    print(("ok:   " if cond else "FAIL: ") + msg)
    if not cond:
        fails += 1


def make_image(w, h, seed=0):
    """Smooth colours with some detail: a mix of gradients, discs and mild noise."""
    rng = np.random.default_rng(seed)
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    r = 128 + 100 * np.sin(x / 23.0 + seed) * np.cos(y / 37.0)
    g = 128 + 100 * np.sin((x + y) / 31.0)
    b = 128 + 100 * np.cos(x / 17.0 - y / 29.0)
    img = np.stack([r, g, b], -1)
    for _ in range(6):
        cx, cy, rad = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(4, max(5, min(w, h) / 3))
        m = (x - cx) ** 2 + (y - cy) ** 2 < rad ** 2
        img[m] = rng.uniform(0, 255, 3)
    img += rng.normal(0, 3, img.shape)
    return Image.fromarray(np.clip(img, 0, 255).astype(np.uint8))


def jpeg_bytes(im, **kw):
    b = io.BytesIO()
    im.save(b, "JPEG", **kw)
    return b.getvalue()


def run(args, td):
    r = subprocess.run([EXE] + args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=ENV)
    return r.returncode, r.stdout.decode().strip(), r.stderr.decode().strip()


def decode_raw(data, k, td, name="t"):
    p = os.path.join(td, name + ".jpg")
    o = os.path.join(td, name + ".rgb")
    open(p, "wb").write(data)
    rc, out, err = run(["raw", p, str(k), o], td)
    if rc != 0:
        return None, out + err
    w, h = [int(v) for v in out.split()[:2]]
    return np.fromfile(o, np.uint8).reshape(h, w, 3), out


def luma(a):
    a = a.astype(np.float32)
    return 0.299 * a[..., 0] + 0.587 * a[..., 1] + 0.114 * a[..., 2]


def q2_py(v, x, y):
    bayer = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]
    v = v + (bayer[y & 3][x & 3] * 85) // 16 - 40
    v = max(v, 0)
    return min((v + 42) // 85, 3)


def main():
    global EXE
    with tempfile.TemporaryDirectory() as td:
        EXE = os.path.join(td, "jpeg_host")
        subprocess.check_call(["gcc", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-fsanitize=address,undefined",
                               "-fno-sanitize-recover=undefined", "-DIMG_HOST", "-I", os.path.join(ROOT, "main"), "-o", EXE,
                               os.path.join(HERE, "jpeg_host.c"), os.path.join(ROOT, "main/jpeg.c")])

        # 1. full-size decode against Pillow
        cases = [
            ("gray", "L", dict(quality=90), 130, 97, 1.0, 3),
            ("444", "RGB", dict(quality=92, subsampling=0), 133, 91, 1.0, 3),
            ("420", "RGB", dict(quality=90, subsampling=2), 133, 91, 3.0, 4),
            ("422", "RGB", dict(quality=85, subsampling=1), 131, 95, 3.0, 4),
            ("opt", "RGB", dict(quality=80, subsampling=0, optimize=True), 64, 64, 1.0, 3),
            ("prog444", "RGB", dict(quality=90, subsampling=0, progressive=True), 133, 91, 1.0, 3),
            ("prog420", "RGB", dict(quality=90, subsampling=2, progressive=True), 200, 150, 3.0, 4),
            ("proggray", "L", dict(quality=90, progressive=True), 111, 77, 1.0, 3),
            ("tiny1x1", "RGB", dict(quality=90), 1, 1, 3.0, 8),
            ("tiny7x5", "RGB", dict(quality=90, subsampling=0), 7, 5, 1.0, 3),
            ("odd17x33", "RGB", dict(quality=90, subsampling=2), 17, 33, 4.0, 6),
            ("big", "RGB", dict(quality=85, subsampling=2), 640, 480, 3.0, 5),
            ("qlow", "RGB", dict(quality=15, subsampling=0), 120, 80, 1.0, 3),
            ("qhigh", "RGB", dict(quality=100, subsampling=0), 120, 80, 1.0, 3),
        ]
        for rs in (None, 1, 4):  # Pillow versions differ on restart options: try, skip quietly if unsupported
            try:
                kw = dict(quality=90, subsampling=0)
                if rs:
                    kw["restart_marker_blocks"] = rs
                    cases.append(("restart%d" % rs, "RGB", kw, 100, 70, 1.0, 3))
            except Exception:
                pass
        base = {}
        for name, mode, kw, w, h, mean_tol, max_tol in cases:
            im = make_image(w, h, seed=len(name)).convert(mode)
            try:
                data = jpeg_bytes(im, **kw)
            except Exception as e:  # option not supported by this Pillow
                print("skip: %s (%s)" % (name, e))
                continue
            ref = np.asarray(Image.open(io.BytesIO(data)).convert("RGB")).astype(np.int32)
            mine, info = decode_raw(data, 8, td)
            check(mine is not None and mine.shape == ref.shape, "%s: decodes to %s" % (name, None if mine is None else mine.shape))
            if mine is None or mine.shape != ref.shape:
                continue
            d = np.abs(mine.astype(np.int32) - ref)
            dl = np.abs(luma(mine) - luma(ref))
            # 4:4:4 and grey must match libjpeg to the last bit or two; with subsampling libjpeg smooths the colour
            # (fancy upsampling), this decoder repeats samples, so the 99th percentile is compared there
            lim = dl.max() if mean_tol <= 1.0 else np.percentile(dl, 99)
            check(d.mean() <= mean_tol and lim <= max_tol, "%s: mean diff %.2f (<= %.1f), luma diff %.1f (<= %d)" % (name, d.mean(), mean_tol, lim, max_tol))
            base[name] = (data, mine)

        # 2. progressive == baseline for the same coefficients, at every scale (tests the stored subset and the refinement)
        for sub, tag in ((0, "444"), (2, "420"), (1, "422")):
            for w, h in ((200, 150), (97, 61)):
                im = make_image(w, h, seed=7)
                b = jpeg_bytes(im, quality=88, subsampling=sub)
                p = jpeg_bytes(im, quality=88, subsampling=sub, progressive=True)
                for k in (8, 4, 2, 1):
                    a, _ = decode_raw(b, k, td, "b")
                    c, _ = decode_raw(p, k, td, "p")
                    check(a is not None and c is not None and a.shape == c.shape and np.array_equal(a, c),
                          "progressive == baseline, %s %dx%d, scale %d/8" % (tag, w, h, k))

        # 3. reduced scales against a box reduction of the full decode (full blocks only)
        im = make_image(256, 192, seed=3)
        data = jpeg_bytes(im, quality=90, subsampling=0)
        full = np.asarray(Image.open(io.BytesIO(data)).convert("RGB")).astype(np.float32)
        for k, tol in ((1, 3.0), (2, 5.0), (4, 7.0)):
            mine, _ = decode_raw(data, k, td)
            f = 8 // k
            ref = full.reshape(full.shape[0] // f, f, full.shape[1] // f, f, 3).mean((1, 3))
            d = np.abs(mine.astype(np.float32) - ref).mean()
            check(mine.shape[:2] == ref.shape[:2] and d <= tol, "scale %d/8: %s, mean diff to a box reduction %.2f (<= %.1f)" % (k, mine.shape, d, tol))

        # 4. jpeg_to_img: size, dither identical to the reference quantiser, reduction keeps the average colour
        im = make_image(160, 120, seed=5)
        data = jpeg_bytes(im, quality=90, subsampling=0)
        open(os.path.join(td, "i.jpg"), "wb").write(data)
        rc, out, _ = run(["img", os.path.join(td, "i.jpg"), "640", "480", os.path.join(td, "i.px")], td)
        px = np.fromfile(os.path.join(td, "i.px"), np.uint8).reshape(120, 160)
        raw, _ = decode_raw(data, 8, td)
        exp = np.zeros((120, 160), np.uint8)
        for y in range(120):
            for x in range(160):
                r, g, b = (int(v) for v in raw[y, x])
                exp[y, x] = (q2_py(b, x, y) << 4) | (q2_py(g, x, y) << 2) | q2_py(r, x, y)
        check(rc == 0 and np.array_equal(px, exp), "jpeg_to_img at 1:1 equals the reference quantiser (%s)" % out)
        big = make_image(1024, 768, seed=9)
        for kw, name in ((dict(quality=85), "baseline"), (dict(quality=85, progressive=True), "progressive")):
            data = jpeg_bytes(big, **kw)
            open(os.path.join(td, "b.jpg"), "wb").write(data)
            rc, out, _ = run(["img", os.path.join(td, "b.jpg"), "100", "100", os.path.join(td, "b.px")], td)
            w, h = [int(v) for v in out.split()[:2]]
            px = np.fromfile(os.path.join(td, "b.px"), np.uint8).reshape(h, w)
            mean = np.array([(px & 3).mean() * 85, ((px >> 2) & 3).mean() * 85, ((px >> 4) & 3).mean() * 85])
            refm = np.asarray(Image.open(io.BytesIO(data)).convert("RGB")).reshape(-1, 3).mean(0)
            check(rc == 0 and w <= 100 and h <= 100 and abs(w / h - 4 / 3) < 0.05 and np.abs(mean - refm).max() < 12,
                  "%s 1024x768 -> %dx%d thumbnail, mean colour %s vs %s" % (name, w, h, mean.round(0), refm.round(0)))

        # 4b. a progressive picture that does not fit the coefficient budget is decoded smaller, not wrongly
        small = os.path.join(td, "jpeg_host_small")
        subprocess.check_call(["gcc", "-O1", "-g", "-fsanitize=address,undefined", "-DIMG_HOST", "-DJPEG_COEF_BUDGET=250000", "-I", os.path.join(ROOT, "main"),
                               "-o", small, os.path.join(HERE, "jpeg_host.c"), os.path.join(ROOT, "main/jpeg.c")])
        data = jpeg_bytes(make_image(1024, 768, seed=2), quality=85, progressive=True, subsampling=2)
        open(os.path.join(td, "s.jpg"), "wb").write(data)
        r = subprocess.run([small, "img", os.path.join(td, "s.jpg"), "1024", "768", os.path.join(td, "s.px")], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=ENV)
        w, h = [int(v) for v in r.stdout.decode().split()[:2]]
        px = np.fromfile(os.path.join(td, "s.px"), np.uint8).reshape(h, w)
        cols = np.stack([(px & 3), ((px >> 2) & 3), ((px >> 4) & 3)], -1)
        check(r.returncode == 0 and w < 1024 and abs(w / h - 4 / 3) < 0.05 and cols.reshape(-1, 3).mean(0).min() > 0.8,
              "budget too small for 1/1: result %dx%d, no blank columns or rows" % (w, h))
        z = (px == 0).mean()      # black pixels overall; an unfilled strip at an edge would be far blacker than that
        check((px[:, -4:] == 0).mean() < z + 0.15 and (px[-4:, :] == 0).mean() < z + 0.15, "the reduced result covers the whole picture (black: %.2f overall)" % z)

        # 5. damaged files: never crash (sanitizers on); a cut file still gives a picture
        rng = np.random.default_rng(1)
        for name, kw in (("baseline", dict(quality=85, subsampling=2)), ("progressive", dict(quality=85, subsampling=2, progressive=True))):
            data = jpeg_bytes(make_image(300, 200, seed=4), **kw)
            for frac in (0.3, 0.6, 0.9):
                got, info = decode_raw(data[:int(len(data) * frac)], 8, td)
                check(got is not None and info.split()[-1] == "1", "%s cut at %d%%: still decodes, flagged truncated (%s)" % (name, frac * 100, info))
            for i in range(60):
                d = bytearray(data)
                for _ in range(int(rng.integers(1, 40))):
                    d[int(rng.integers(2, len(d)))] = int(rng.integers(0, 256))
                if i % 4 == 0:
                    d = d[:int(rng.integers(10, len(d)))]
                p = os.path.join(td, "x.jpg")
                open(p, "wb").write(d)
                for k in (8, 1):
                    rc, out, err = run(["raw", p, str(k), os.path.join(td, "x.rgb")], td)
                    if rc not in (0, 1):
                        check(False, "%s damaged #%d scale %d: crashed (exit %d) %s" % (name, i, k, rc, err[:300]))
                        break
                else:
                    continue
                break
            else:
                check(True, "%s: 60 damaged files decoded at 1/1 and 1/8 without a crash" % name)
        for junk in (b"", b"\xff\xd8", b"\xff\xd8\xff", b"\xff\xd8\xff\xe0\x00\x10JFIF", bytes(range(256)) * 4):
            open(os.path.join(td, "j.jpg"), "wb").write(junk)
            rc, out, err = run(["raw", os.path.join(td, "j.jpg"), "8", os.path.join(td, "j.rgb")], td)
            check(rc in (0, 1) and "Sanitizer" not in err, "junk of %d bytes rejected cleanly" % len(junk))
        # unsupported kinds are named, not crashed on
        cm = Image.new("CMYK", (16, 16), (10, 20, 30, 40))
        rc, out, _ = (lambda p: (open(p, "wb").write(jpeg_bytes(cm)), run(["raw", p, "8", os.path.join(td, "c.rgb")], td))[1])(os.path.join(td, "cmyk.jpg"))
        check(rc == 1 and out == "error -6", "CMYK is refused with the 'kind not supported' code (%s)" % out)
    print("ALL PASSED" if not fails else "%d FAILED" % fails)
    sys.exit(1 if fails else 0)


main()
