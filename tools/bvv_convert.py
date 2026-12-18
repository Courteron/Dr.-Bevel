#!/usr/bin/env python3
"""Prepare videos for Bevel OS: MP4 (or anything ffmpeg reads) -> .bvv.

Bevel OS draws 64 colours (RGB222) and cannot decode H.264 itself, so a video is prepared once on a PC:
  * resized to fit a small box (default 320x240, aspect ratio kept),
  * resampled to a fixed frame rate (default 24 fps),
  * colours reduced to RGB222 with a *fixed* ordered dither (so still areas stay identical from frame to frame),
  * stored as key frames + delta frames, run-length coded (see docs/VIDEO.md for the exact format).

Usage:
  python tools/bvv_convert.py movie.mp4                 -> movie.bvv next to the source
  python tools/bvv_convert.py E:\\                       -> every video on the drive that has no up-to-date .bvv
  python tools/bvv_convert.py a.mp4 b.mkv --size 240x160 --fps 20
Needs: Python 3, numpy (pip install numpy) and ffmpeg (in PATH, or tools/ffmpeg/ffmpeg.exe, or --ffmpeg PATH).
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import time

import numpy as np

MAGIC = b"BVV1"
HEADER_SIZE = 32
KEY_FLAG = 0x80000000
VIDEO_EXTS = {".mp4", ".m4v", ".mov", ".mkv", ".avi", ".webm", ".mpg", ".mpeg", ".wmv", ".flv"}

OP_LITERAL, OP_SKIP, OP_RUN = 0, 1, 2
GAP_MERGE = 4      # an unchanged gap shorter than this is cheaper to copy than to skip
RUN_MIN = 4        # a run shorter than this is cheaper as literal pixels

BAYER4 = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]], dtype=np.float32)


# ----------------------------------------------------------------------------------------------- colour reduction
def threshold_planes(w, h, dither=True):
    """One ordered-dither threshold plane per channel (each channel uses a shifted copy of the matrix)."""
    planes = []
    for c in range(3):
        if dither:
            t = (np.roll(BAYER4, shift=(c, 2 * c), axis=(0, 1)) + 0.5) / 16.0
            planes.append(np.tile(t, (h // 4 + 1, w // 4 + 1))[:h, :w])
        else:
            planes.append(np.full((h, w), 0.5, dtype=np.float32))
    return planes


def make_lut(gamma):
    x = np.arange(256, dtype=np.float32) / 255.0
    return (np.power(x, gamma) * 3.0).astype(np.float32)


def quantize(rgb, planes, lut):
    """rgb: (h, w, 3) uint8 -> (h*w,) uint8 RGB222 pixels, byte = (B << 4) | (G << 2) | R."""
    v = lut[rgb]
    out = np.zeros(rgb.shape[:2], dtype=np.uint8)
    for c, shift in ((0, 0), (1, 2), (2, 4)):
        q = np.floor(v[..., c] + planes[c]).clip(0, 3).astype(np.uint8)
        out |= q << shift
    return out.reshape(-1)


# ------------------------------------------------------------------------------------------------ frame coding
def _count(out, op, cnt):
    """Append one token for `cnt` pixels (1..65599)."""
    if cnt <= 63:
        out.append((op << 6) | (cnt - 1))
    else:
        out.append((op << 6) | 63)
        out += (cnt - 64).to_bytes(2, "little")


def _emit(out, op, cnt, payload=None):
    while cnt > 0:
        c = min(cnt, 65599)
        _count(out, op, c)
        if op == OP_LITERAL:
            out += payload[:c].tobytes()
            payload = payload[c:]
        elif op == OP_RUN:
            out.append(int(payload))
        cnt -= c


def _changed(out, cur, s, e):
    seg = cur[s:e]
    n = e - s
    if n < RUN_MIN:
        _emit(out, OP_LITERAL, n, seg)
        return
    b = np.flatnonzero(seg[1:] != seg[:-1]) + 1
    starts = np.concatenate(([0], b))
    lens = np.concatenate((b, [n])) - starts
    keep = lens >= RUN_MIN
    pos = 0
    for st, ln in zip(starts[keep].tolist(), lens[keep].tolist()):
        if st > pos:
            _emit(out, OP_LITERAL, st - pos, seg[pos:st])
        _emit(out, OP_RUN, ln, seg[st])
        pos = st + ln
    if pos < n:
        _emit(out, OP_LITERAL, n - pos, seg[pos:])


def encode_frame(cur, prev, key):
    """cur, prev: 1-D uint8 pixel arrays. A key frame never refers to the previous one."""
    n = cur.size
    out = bytearray()
    if key or prev is None:
        _changed(out, cur, 0, n)
        return bytes(out)
    d = (cur != prev).astype(np.int8)
    edges = np.flatnonzero(np.diff(np.concatenate(([0], d, [0]))))
    segs = []
    for s, e in zip(edges[0::2].tolist(), edges[1::2].tolist()):
        if segs and s - segs[-1][1] < GAP_MERGE:
            segs[-1][1] = e
        else:
            segs.append([s, e])
    pos = 0
    for s, e in segs:
        if s > pos:
            _emit(out, OP_SKIP, s - pos)
        _changed(out, cur, s, e)
        pos = e
    if pos < n:
        _emit(out, OP_SKIP, n - pos)
    return bytes(out)


def decode_frame(data, fb, key):
    """Reference decoder (same rules as main/bvv.c). fb: 1-D uint8 array updated in place. Raises ValueError."""
    n = fb.size
    p = o = 0
    while o < n:
        if p >= len(data):
            raise ValueError("frame ends early")
        t = data[p]; p += 1
        op, cnt = t >> 6, t & 63
        if cnt == 63:
            cnt = 64 + data[p] + (data[p + 1] << 8); p += 2
        else:
            cnt += 1
        if cnt > n - o:
            raise ValueError("run past the end of the frame")
        if op == OP_LITERAL:
            fb[o:o + cnt] = np.frombuffer(data, dtype=np.uint8, count=cnt, offset=p); p += cnt
        elif op == OP_SKIP:
            if key:
                raise ValueError("skip in a key frame")
        elif op == OP_RUN:
            fb[o:o + cnt] = data[p]; p += 1
        else:
            raise ValueError("bad opcode")
        o += cnt
    if p != len(data):
        raise ValueError("trailing bytes")


# --------------------------------------------------------------------------------------------------- ffmpeg
def find_ffmpeg(explicit=None):
    here = os.path.dirname(os.path.abspath(__file__))
    cands = [explicit, os.environ.get("FFMPEG"), os.path.join(here, "ffmpeg", "ffmpeg.exe"),
             os.path.join(here, "ffmpeg", "ffmpeg"), shutil.which("ffmpeg")]
    for c in cands:
        if c and (os.path.isfile(c) or shutil.which(c)):
            return c
    return None


def probe(ffmpeg, path):
    """(display_w, display_h, duration_s) from `ffmpeg -i` (no ffprobe needed)."""
    r = subprocess.run([ffmpeg, "-hide_banner", "-i", path], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    text = r.stderr.decode("utf-8", "replace")
    m = re.search(r"Video:.*?,\s*(\d{2,5})x(\d{2,5})", text)
    if not m:
        raise RuntimeError("no video stream found in " + path)
    w, h = int(m.group(1)), int(m.group(2))
    sar = re.search(r"SAR (\d+):(\d+)", text)
    if sar and int(sar.group(2)) and int(sar.group(1)):
        w = int(round(w * int(sar.group(1)) / int(sar.group(2))))
    rot = re.search(r"rotation of (-?[\d.]+) degrees", text)
    if rot and int(round(abs(float(rot.group(1))))) % 180 == 90:
        w, h = h, w
    dur = 0.0
    d = re.search(r"Duration: (\d+):(\d+):(\d+(?:\.\d+)?)", text)
    if d:
        dur = int(d.group(1)) * 3600 + int(d.group(2)) * 60 + float(d.group(3))
    return w, h, dur


def fit_size(sw, sh, box_w, box_h):
    s = min(box_w / sw, box_h / sh)
    w = max(16, int(sw * s) // 2 * 2)
    h = max(16, int(sh * s) // 2 * 2)
    return w, h


# --------------------------------------------------------------------------------------------------- convert
def convert(src, dst, ffmpeg, box=(320, 240), fps=24, gate=8, key_seconds=2.0, gamma=1.0, dither=True,
            dump_expected=None, quiet=False):
    sw, sh, dur = probe(ffmpeg, src)
    w, h = fit_size(sw, sh, *box)
    key_every = max(1, int(round(key_seconds * fps)))
    est = int(dur * fps) if dur else 0
    cmd = [ffmpeg, "-v", "error", "-i", src, "-an", "-sn",
           "-vf", "fps=%d,scale=%d:%d:flags=area,format=rgb24" % (fps, w, h),
           "-f", "rawvideo", "-pix_fmt", "rgb24", "-"]
    planes = threshold_planes(w, h, dither)
    lut = make_lut(gamma)
    fsz = w * h * 3
    tmp = dst + ".part"
    offsets, prev, ref = [], None, None
    t0 = last = time.time()
    n = 0
    max_frame = 0
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE)
    dump = open(dump_expected, "wb") if dump_expected else None
    try:
        with open(tmp, "wb") as f:
            f.write(b"\0" * HEADER_SIZE)
            while True:
                buf = proc.stdout.read(fsz)
                if len(buf) < fsz:
                    break
                rgb = np.frombuffer(buf, dtype=np.uint8).reshape(h, w, 3)
                key = (n % key_every == 0)
                if ref is None or key:
                    ref = rgb.copy()
                else:
                    moved = np.abs(rgb.astype(np.int16) - ref.astype(np.int16)).max(axis=2) > gate
                    ref[moved] = rgb[moved]
                cur = quantize(ref, planes, lut)
                if not key and prev is not None and np.count_nonzero(cur != prev) > cur.size // 2:
                    key = True                       # scene cut: a key frame is smaller than a huge delta
                data = encode_frame(cur, prev, key)
                offsets.append(f.tell() | (KEY_FLAG if key else 0))
                f.write(data)
                max_frame = max(max_frame, len(data))
                if dump:
                    dump.write(cur.tobytes())
                prev = cur
                n += 1
                if not quiet and time.time() - last > 1.0:
                    last = time.time()
                    pct = " (%d%%)" % min(100, 100 * n // est) if est else ""
                    print("\r  frame %d%s  %.1f frames/s   " % (n, pct, n / (last - t0)), end="", flush=True)
            if proc.wait() != 0 or n == 0:
                raise RuntimeError("ffmpeg could not decode " + src)
            index_off = f.tell()
            if index_off >= KEY_FLAG:
                raise RuntimeError("the prepared file would exceed 2 GB")
            offsets.append(index_off)
            f.write(struct.pack("<%dI" % len(offsets), *offsets))
            f.seek(0)
            f.write(struct.pack("<4sHHHHIIIII", MAGIC, w, h, fps, 1, n, index_off, max_frame, key_every, 0))
    except BaseException:
        proc.kill()
        if os.path.exists(tmp):
            os.remove(tmp)
        raise
    finally:
        if dump:
            dump.close()
    os.replace(tmp, dst)
    size = os.path.getsize(dst)
    secs = n / fps
    if not quiet:
        print("\r  %dx%d, %d frames (%.1f s), %.1f MB, %.0f KB/s%s" % (w, h, n, secs, size / 1e6, size / 1024 / secs,
              "   <-- high for a USB stick: try --gate 16 or a smaller --size" if size / 1024 / secs > 600 else "        "))
    return dict(w=w, h=h, frames=n, size=size)


def collect(paths, force):
    jobs = []
    for p in paths:
        if os.path.isdir(p):
            for root, dirs, files in os.walk(p):
                dirs[:] = [d for d in dirs if not d.startswith((".", "$")) and d.lower() != "system volume information"]
                for fn in sorted(files):
                    if os.path.splitext(fn)[1].lower() in VIDEO_EXTS:
                        jobs.append(os.path.join(root, fn))
        else:
            jobs.append(p)
    out = []
    for s in jobs:
        d = os.path.splitext(s)[0] + ".bvv"
        if not force and os.path.exists(d) and os.path.getmtime(d) >= os.path.getmtime(s):
            print("already prepared: " + s)
            continue
        out.append((s, d))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description="Prepare videos for Bevel OS (MP4 -> .bvv).")
    ap.add_argument("inputs", nargs="+", help="video files, or folders / drives to scan")
    ap.add_argument("-o", "--output", help="output file (only with a single input file)")
    ap.add_argument("--size", default="320x240", help="largest picture size, aspect ratio kept (default 320x240; 240x160 suits the SPI screen)")
    ap.add_argument("--fps", type=int, default=24)
    ap.add_argument("--gate", type=int, default=8, help="ignore colour changes smaller than this (0-255) to remove noise and shrink the file")
    ap.add_argument("--key-seconds", type=float, default=2.0, help="distance between key frames (seeking granularity)")
    ap.add_argument("--gamma", type=float, default=1.0, help="above 1 darkens the mid-tones, below 1 brightens them")
    ap.add_argument("--no-dither", action="store_true")
    ap.add_argument("--force", action="store_true", help="convert even if an up-to-date .bvv exists")
    ap.add_argument("--ffmpeg", help="path of ffmpeg")
    a = ap.parse_args(argv)
    ff = find_ffmpeg(a.ffmpeg)
    if not ff:
        print("ffmpeg not found. Install it (Windows: winget install Gyan.FFmpeg) or put ffmpeg.exe in tools\\ffmpeg\\.")
        return 2
    m = re.fullmatch(r"(\d+)x(\d+)", a.size)
    if not m:
        print("--size must look like 320x240")
        return 2
    box = (int(m.group(1)), int(m.group(2)))
    # Windows passes a dropped drive as "E:\" and the C runtime turns the final \" into a quote: undo that
    inputs = []
    for p in a.inputs:
        p = p.rstrip('"')
        if len(p) == 2 and p[1] == ":":
            p += "\\"
        inputs.append(p)
    jobs = collect(inputs, a.force)
    if a.output:
        if len(jobs) != 1:
            print("--output needs exactly one input file")
            return 2
        jobs = [(jobs[0][0], a.output)]
    if not jobs:
        print("nothing to do")
        return 0
    bad = 0
    for i, (s, d) in enumerate(jobs, 1):
        print("[%d/%d] %s" % (i, len(jobs), s))
        try:
            convert(s, d, ff, box, a.fps, a.gate, a.key_seconds, a.gamma, not a.no_dither)
        except Exception as e:  # keep going with the other files
            print("  failed: %s" % e)
            bad += 1
    print("done, %d prepared, %d failed" % (len(jobs) - bad, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
