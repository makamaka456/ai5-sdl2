#!/usr/bin/env python3
"""sl.py <cycles> [every_n_clicks] : play from a new game; every N lines save to slot 7, load it back, compare screens."""
import sys, os, re, subprocess, time
import numpy as np, difflib
from PIL import Image
CYC = int(sys.argv[1]); EVERY = int(sys.argv[2]) if len(sys.argv) > 2 else 5
OUT = '/tmp/claude-0/nn/n43/sl'; os.makedirs(OUT, exist_ok=True)
for f in os.listdir(OUT): os.remove(os.path.join(OUT, f))
DISP = os.environ.get('DISPLAY', ':5')
SAVE = '/tmp/claude-0/nn/n43/sl_save'; subprocess.run(['rm', '-rf', SAVE])
env = dict(os.environ, DISPLAY=DISP, SDL_AUDIODRIVER='dummy', AI5_LOG_MES='1', NN_DEBUG_CHOICE='1', AI5_SAVE_DIR=SAVE, AI5_SINGLE_WINDOW='1', NN_DEBUG_CG=os.environ.get('NN_DEBUG_CG', ''))
def xd(*a): subprocess.run(['xdotool', *map(str, a)], env=env, stderr=subprocess.DEVNULL)
def shot(path): subprocess.run(['import', '-window', 'root', '-crop', '640x480+320+240', path], env=env, stderr=subprocess.DEVNULL)
def img(path): return np.asarray(Image.open(path).convert('RGB')).astype(int)
os.chdir('/home/user/gamedata/nonomura')
logf = open(f'{OUT}/log', 'w')
p = subprocess.Popen(['/home/user/ai5-sdl2/build/ai5', '--game=nonomura', '.'], env=env, stdout=logf, stderr=subprocess.STDOUT)
def log(): return open(f'{OUT}/log', errors='replace').read().split('\n')
time.sleep(7); xd('mousemove', 640, 517); time.sleep(1); xd('click', 1); time.sleep(3)
clicks = 0; cyc = 0; res = []; nlog = 0
WT = '/home/user/elf-games-private/notes/nonomura/walkthrough-ko.txt'
def norm(x): return re.sub(r'[^0-9A-Za-z\uac00-\ud7a3]', '', x)
sec = {}; cur = None
for line in open(WT, encoding='utf8'):
    t = line.strip(); m = re.match(r'^엔딩\s*(\w+)$', t)
    if m: cur = m.group(1); sec.setdefault(cur, []); continue
    if cur and t and not t.startswith('('): sec[cur].append(t)
lines = sec[os.environ.get('ENDING', '2')]; used = [False] * len(lines); seen = {}
ptr = [0]
def choose(texts):
    best, bi, bj = 0, None, None
    for i, t in enumerate(texts):
        nt = norm(t)
        for j in range(ptr[0], min(len(lines), ptr[0] + 6)):
            if used[j]: continue
            r = difflib.SequenceMatcher(None, nt, norm(lines[j])).ratio() - 0.02 * (j - ptr[0])
            if r > best: best, bi, bj = r, i, j
    if best >= 0.40: used[bj] = True; ptr[0] = bj + 1; return bi
    c = seen.setdefault('|'.join(texts), [0] * len(texts)); i = min(range(len(texts)), key=lambda k: c[k]); c[i] += 1; return i
def handle_choice():
    L = log(); idx = [i for i, l in enumerate(L) if 'CHOICE 0 ' in l]
    global nlog
    if idx and idx[-1] >= nlog and (len(L) - 1 - idx[-1]) <= 6:
        time.sleep(0.8); L = log(); nlog = len(L)
        k = max(i for i, l in enumerate(L) if 'CHOICE 0 ' in l); texts = []
        for l in L[k:k + 3]:
            m = re.match(r'.*CHOICE (\d) (.*)$', l)
            if m and int(m.group(1)) == len(texts): texts.append(m.group(2))
        pick = choose(texts) if texts else 0
        xd('mousemove', 640, 240 + 384 + pick * 18 + 9); time.sleep(0.3); xd('click', 1); time.sleep(0.8)
        return True
    return False
def cur_mes():
    m = [l for l in log() if 'load MES' in l]; return m[-1].split()[-1] if m else '?'
t0 = time.time()
while cyc < CYC and time.time() - t0 < 3000 and p.poll() is None:
    if handle_choice(): continue
    xd('mousemove', 640, 540); xd('click', 1); time.sleep(1.0); clicks += 1
    if clicks % EVERY: continue
    if clicks // EVERY < int(os.environ.get('SKIP', '0')): continue
    if handle_choice(): continue
    mes = cur_mes()
    if not re.match(r's\d+', mes, re.I): continue
    shot(f'{OUT}/c{cyc:02d}_A.png'); time.sleep(1.2); shot(f'{OUT}/c{cyc:02d}_A2.png')
    if np.abs(img(f'{OUT}/c{cyc:02d}_A.png') - img(f'{OUT}/c{cyc:02d}_A2.png')).sum(-1).__gt__(60).mean() > 0.002: continue
    _g = np.asarray(Image.open(f'{OUT}/c{cyc:02d}_A.png').convert('L')).astype(int)
    if _g[:370].mean() < 3 and _g[380:460, 10:630].mean() < 3: continue   # blackout gap without a message window
    # save to slot 7
    xd('click', 3); time.sleep(1.5); xd('mousemove', 852, 274); time.sleep(0.4); xd('click', 1); time.sleep(2)
    xd('mousemove', 600, 548); time.sleep(0.4); xd('click', 1); time.sleep(1.2)
    xd('mousemove', 630, 492); time.sleep(0.4); xd('click', 1); time.sleep(3)
    # close the save screen, then open the menu again and load slot 7
    xd('mousemove', 640, 540); xd('click', 3); time.sleep(1.8); xd('click', 3); time.sleep(1.5); xd('mousemove', 850, 322); time.sleep(0.4); xd('click', 1); time.sleep(2)
    xd('mousemove', 600, 548); time.sleep(0.4); xd('click', 1); time.sleep(1.2)
    xd('mousemove', 582, 492); time.sleep(0.4); xd('click', 1); time.sleep(5)
    shot(f'{OUT}/c{cyc:02d}_B.png')
    a = img(f'{OUT}/c{cyc:02d}_A.png'); b = img(f'{OUT}/c{cyc:02d}_B.png')
    up = np.abs(a[:370] - b[:370]).sum(-1) > 60
    ratio = float(up.mean())
    res.append((cyc, mes, round(ratio * 100, 2)))
    print(f'cycle {cyc} {mes} diff_above_dialog={ratio*100:.2f}%', flush=True)
    cyc += 1
    if os.environ.get('STOP_ON_DIFF') and ratio > 0.005:
        print('STOP: diff found', flush=True); break
p.kill()
open(f'{OUT}/result.txt', 'w').write('\n'.join(map(str, res)) + '\n')
