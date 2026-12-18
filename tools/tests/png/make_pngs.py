# Génère des PNG de test : RGB, RGBA, gris, gris+alpha, 1 bit, palette 4 et 8 bits, gris 16 bits, RGB 16 bits,
# une grande image (réduction) et une image tronquée. (Les PNG entrelacés ne sont pas pris en charge.)
import math, struct, zlib
from PIL import Image

def grad(w, h, mode):
    im = Image.new(mode, (w, h)); px = im.load()
    for y in range(h):
        for x in range(w):
            r = int(255 * x / w); g = int(255 * y / h); b = int(127 + 127 * math.sin(x / 17.0 + y / 23.0))
            px[x, y] = {'RGB': (r, g, b), 'RGBA': (r, g, b, int(255 * (x % 64) / 63)), 'L': r,
                        'LA': (r, int(255 * y / h)), '1': 1 if (x // 8 + y // 8) % 2 else 0}[mode]
    return im

for name, im in {'rgb8': grad(301, 200, 'RGB'), 'rgba8': grad(257, 129, 'RGBA'), 'gray8': grad(100, 77, 'L'),
                 'graya8': grad(90, 60, 'LA'), 'bw1': grad(97, 64, '1'), 'big': grad(2000, 1500, 'RGB')}.items():
    im.save(name + '.png')
grad(120, 80, 'RGB').quantize(16).save('pal4.png', bits=4)
grad(120, 80, 'RGB').quantize(200).save('pal8.png')

def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
w, h = 50, 40
raw = b''.join(b'\x00' + b''.join(struct.pack('>HHH', x * 1300, y * 1600, 40000) for x in range(w)) for y in range(h))
open('rgb16.png', 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 16, 2, 0, 0, 0)) +
                              chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))
full = open('big.png', 'rb').read()
open('trunc.png', 'wb').write(full[:len(full) // 2])
