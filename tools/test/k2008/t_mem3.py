# memory menu test: click every entry of the scene list, click through the scene, check we are back at the menu
import os
from PIL import Image, ImageChops, ImageStat
exec(open('/tmp/k2run/drive.py').read())
tag = os.environ.get('TAG', 'm')
nent = int(os.environ.get('NENT', '9'))
def diff(a, b):
    d = ImageChops.difference(Image.open(a).convert('RGB'), Image.open(b).convert('RGB'))
    return sum(ImageStat.Stat(d).mean) / 3
wait(5)
if os.environ.get('SCENEMODE'): click(350, 20); wait(1.5)  # TINA opens in CG mode
move(300, 450); wait(0.5); shot(tag + '_ref')
ref = f'/tmp/k2run/{tag}_ref.png'
res = []
start = int(os.environ.get('START', '0'))
for _ in range(start // (4 if os.environ.get('GRID') else 9)):
    click(390, 335); wait(1.0)
move(300, 450); wait(0.5); shot(tag + '_ref')
for n in range(start, nent):
    per = 4 if os.environ.get('GRID') else 9
    i = n % per
    if n and i == 0:
        click(390, 335); wait(1.0); move(300, 450); wait(0.5); shot(tag + '_ref'); ref = f'/tmp/k2run/{tag}_ref.png'
    if per == 4: click((156, 340)[i % 2], (118, 246)[i // 2])  # TINA: thumbnail grid
    else: click(520, 58 + 22 * i)
    wait(1.5)
    steps = 0; back = False; peak = 0
    for s in range(90):
        click(320, 330); move(300, 450); wait(0.5); steps += 1
        shot(tag + '_cur')
        d = diff(ref, f'/tmp/k2run/{tag}_cur.png'); peak = max(peak, d)
        if s > 1 and d < 3 and peak > 8:
            back = True; break
    shot('%s_e%02d' % (tag, n))
    res.append((n + 1, back, steps))
    print('ENTRY', n + 1, 'back' if back else 'NOT_BACK', steps, flush=True)
open(f'/tmp/k2run/{tag}_res.txt', 'w').write('\n'.join(f'{a} {b} {c}' for a, b, c in res))
