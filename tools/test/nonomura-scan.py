#!/usr/bin/env python3
"""scan.py <dir>... : flag frames that look like a floating face / key-color leak."""
import sys, glob
import numpy as np
from PIL import Image
flag = []
for d in sys.argv[1:]:
    for f in sorted(glob.glob(d + '/*.png')):
        a = np.asarray(Image.open(f).convert('RGB')).astype(int)
        up = a[:370]                      # above the message window
        r, g, b = up[..., 0], up[..., 1], up[..., 2]
        green = int(((g > 200) & (r < 60) & (b < 60)).sum())
        lum = up.sum(-1) / 3
        dark = float((lum < 12).mean())
        # sprite-on-black: mostly black yet a sizeable non-black blob
        blob = int((lum >= 12).sum())
        # magenta key (ff00ff) too
        mag = int(((r > 230) & (b > 230) & (g < 40)).sum())
        why = []
        if green > 0: why.append(f'green={green}')
        if mag > 0: why.append(f'magenta={mag}')
        if dark > 0.55 and blob > 800: why.append(f'sprite_on_black dark={dark:.2f} blob={blob}')
        if why: flag.append((f, ' '.join(why)))
for f, w in flag: print(f, w)
print('flagged', len(flag))
