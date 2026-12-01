#!/usr/bin/env python3
"""하급생(2008) .MMO 그림 → PNG (분석용, H2). 사용: mmo2png.py 입력.MMO 출력.png
.MMO = 헤더 0x28("MMO ", 0,0, 가로, 세로, 0,0, 사각형 가로·세로, 알파 시작까지 압축 크기)
 + LZSS(BGR24, 아래 줄부터, 첫 줄은 왼쪽 화소 누적·나머지는 위 줄 누적)
 + [헤더 마지막 값 != 0이면 LZSS 알파 8비트(사각형 크기, 같은 방식 아님: 원시 줄 순서 확인 필요)]."""
import struct, sys
import numpy as np
from PIL import Image

def lzss(src):
    ring = bytearray(4096); r = 0xfee; out = bytearray(); i = 0; n = len(src)
    while i < n:
        flags = src[i]; i += 1
        for bit in range(8):
            if i >= n: break
            if flags >> bit & 1:
                b = src[i]; i += 1; out.append(b); ring[r] = b; r = (r + 1) & 0xfff
            else:
                if i + 1 >= n: i = n; break
                lo, hi = src[i], src[i + 1]; i += 2
                pos = lo | (hi & 0xf0) << 4; ln = (hi & 0x0f) + 3
                for k in range(ln):
                    b = ring[(pos + k) & 0xfff]; out.append(b); ring[r] = b; r = (r + 1) & 0xfff
    return bytes(out)

def load(path):
    raw = open(path, 'rb').read()
    _, _, _, w, h, _, _, w2, h2, al = struct.unpack('<4s9I', raw[:40])
    d = lzss(raw[40:40 + al] if al else raw[40:])
    rows = len(d) // (w * 3)             # CALFACE처럼 세로가 모자란 그림이 있음
    a = np.frombuffer(d[:rows * w * 3], np.uint8).reshape(rows, w, 3).astype(np.uint32)
    a[0] = np.cumsum(a[0], axis=0)
    a = (np.cumsum(a, axis=0) % 256).astype(np.uint8)[::-1, :, ::-1]
    return Image.fromarray(a), raw, al, (w2, h2)

if __name__ == '__main__':
    im, raw, al, (w2, h2) = load(sys.argv[1]); im.save(sys.argv[2])
    if al:
        m = lzss(raw[40 + al:]); print('알파', len(m), 'bytes (%dx%d=%d)' % (w2, h2, w2 * h2))
