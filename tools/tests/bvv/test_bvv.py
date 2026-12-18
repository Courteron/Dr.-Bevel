#!/usr/bin/env python3
"""Round-trip test of the .bvv format: encoder (tools/bvv_convert.py) -> file -> C decoder (main/bvv.c) == expected frames.
Also checks that corrupt data is rejected. Needs gcc, ffmpeg and numpy.   Run: python tools/tests/bvv/test_bvv.py"""
import os
import subprocess
import sys
import tempfile

import numpy as np

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bvv_convert as bc  # noqa: E402


def check(cond, msg):
    if not cond:
        print("FAIL: " + msg)
        sys.exit(1)
    print("ok:   " + msg)


def main():
    rng = np.random.default_rng(1)
    # 1. encoder <-> reference decoder on awkward data (long runs > 63, > 65599, tiny gaps, noise, key and delta)
    for npix in (7, 64, 1000, 70000 + 3, 200000):
        base = rng.integers(0, 64, npix).astype(np.uint8)
        base[10:npix // 2] = 5
        frames = [base]
        for _ in range(6):
            f = frames[-1].copy()
            for _ in range(20):
                s = int(rng.integers(0, npix)); e = min(npix, s + int(rng.integers(1, 3000)))
                f[s:e] = rng.integers(0, 64, e - s) if rng.random() < 0.5 else int(rng.integers(0, 64))
            if rng.random() < 0.3:
                f[:] = f[0]
            frames.append(f)
        fb = np.zeros(npix, np.uint8)
        prev = None
        for i, f in enumerate(frames):
            key = i == 0 or i == 4
            data = bc.encode_frame(f, prev, key)
            bc.decode_frame(data, fb, key)
            check(np.array_equal(fb, f), "reference round trip, %d pixels, frame %d (%s, %d bytes)" % (npix, i, "key" if key else "delta", len(data)))
            prev = f.copy()
    try:
        bc.decode_frame(b"\x41", np.zeros(10, np.uint8), True)
        check(False, "skip in a key frame is rejected")
    except ValueError:
        check(True, "skip in a key frame is rejected")

    # 2. real video through ffmpeg, decoded by the C code
    ff = bc.find_ffmpeg()
    check(ff is not None, "ffmpeg found")
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "t.mp4")
        subprocess.check_call([ff, "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=30", "-f", "lavfi", "-i",
                               "sine=frequency=440", "-t", "4", "-pix_fmt", "yuv420p", "-c:v", "libx264", "-c:a", "aac", src])
        dst, exp = os.path.join(td, "t.bvv"), os.path.join(td, "exp.raw")
        r = bc.convert(src, dst, ff, box=(320, 240), fps=24, dump_expected=exp, quiet=True)
        check(r["w"] == 320 and r["h"] == 180 and r["frames"] in (96, 97), "converted %dx%d, %d frames, %d bytes" % (r["w"], r["h"], r["frames"], r["size"]))
        exe = os.path.join(td, "bvv_host")
        subprocess.check_call(["gcc", "-O2", "-Wall", "-Wextra", "-fsanitize=address,undefined", "-I", os.path.join(ROOT, "main"), "-o", exe,
                               os.path.join(ROOT, "tools/tests/bvv/bvv_host.c"), os.path.join(ROOT, "main/bvv.c")])
        out = os.path.join(td, "out.raw")
        res = subprocess.run([exe, dst, out], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"))
        check(res.returncode == 0, "C decoder accepts the file: " + res.stdout.decode().strip() + res.stderr.decode().strip())
        check(open(out, "rb").read() == open(exp, "rb").read(), "C decoder output equals the encoder's frames, byte for byte")
        # 3. damage: flipped bytes must be rejected or decode without crashing (sanitizers on), truncation must be rejected
        data = bytearray(open(dst, "rb").read())
        bad = os.path.join(td, "bad.bvv")
        open(bad, "wb").write(data[:len(data) // 2])
        check(subprocess.run([exe, bad, out], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0")).returncode == 1, "truncated file is rejected")
        for k in range(40):
            d = bytearray(data)
            for _ in range(30):
                d[int(rng.integers(32, len(d) - 4 * (r["frames"] + 1)))] ^= int(rng.integers(1, 256))
            open(bad, "wb").write(d)
            rc = subprocess.run([exe, bad, out], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0")).returncode
            check(rc in (0, 1), "corrupted file #%d: no crash (exit %d)" % (k, rc))
    print("ALL PASSED")


main()
