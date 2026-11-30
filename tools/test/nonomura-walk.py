#!/usr/bin/env python3
"""walk.py <ending> [max_seconds] : play nonomura from a new game following the walkthrough."""
import sys, os, re, subprocess, time, difflib, random
END = sys.argv[1]; MAXS = int(sys.argv[2]) if len(sys.argv) > 2 else 900
WT = '/home/user/elf-games-private/notes/nonomura/walkthrough-ko.txt'
OUT = f'/tmp/claude-0/nn/n43/e{END}'; os.makedirs(OUT, exist_ok=True)
for f in os.listdir(OUT): os.remove(os.path.join(OUT, f)) if os.path.isfile(os.path.join(OUT, f)) else None
DISP = os.environ.get('DISPLAY', ':5')
env = dict(os.environ, DISPLAY=DISP, SDL_AUDIODRIVER='dummy', AI5_LOG_MES='1', NN_DEBUG_CHOICE='1',
           AI5_SAVE_DIR=f'/tmp/claude-0/nn/n43/save{END}', AI5_SINGLE_WINDOW='1')
subprocess.run(['rm', '-rf', env['AI5_SAVE_DIR']])
# --- walkthrough ---
def norm(s): return re.sub(r'[^0-9A-Za-z가-힣]', '', s)
sec = {}; cur = None
for line in open(WT, encoding='utf8'):
    t = line.strip()
    m = re.match(r'^엔딩\s*(\w+)$', t)
    if m: cur = m.group(1); sec.setdefault(cur, []); continue
    if cur and t and not t.startswith('('): sec[cur].append(t)
lines = sec[END]; used = [False] * len(lines)
def xd(*a): subprocess.run(['xdotool', *map(str, a)], env=env, stderr=subprocess.DEVNULL)
def shot(name): subprocess.run(['import', '-window', 'root', '-crop', '640x480+320+240', f'{OUT}/{name}.png'], env=env, stderr=subprocess.DEVNULL)
os.chdir('/home/user/gamedata/nonomura')
logf = open(f'{OUT}/log', 'w')
p = subprocess.Popen(['/home/user/ai5-sdl2/build/ai5', '--game=nonomura', '.'], env=env, stdout=logf, stderr=subprocess.STDOUT)
def read_log(): return open(f'{OUT}/log', errors='replace').read().split('\n')
time.sleep(7); xd('mousemove', 640, 517); time.sleep(1); xd('click', 1); time.sleep(3)
NOCTRL = bool(os.environ.get('NOCTRL')); PINT = float(os.environ.get('PINT', '3')); last_adv = time.time()
if not NOCTRL: xd('keydown', 'Control_L')
pos = 0; block = []; block_t = 0; seen_count = {}; events = []; t0 = time.time(); last_growth = time.time(); last_n = 0
nshots = 0; pshots = 0; last_p = time.time(); result = 'TIMEOUT'; choices_done = 0; picks = []
ptr = [0]
def choose(texts):
    """follow the walkthrough in order: compare each entry with the next few expected lines"""
    best, bi, bj = 0, None, None
    for i, t in enumerate(texts):
        nt = norm(t)
        for j in range(ptr[0], min(len(lines), ptr[0] + 6)):
            if used[j]: continue
            r = difflib.SequenceMatcher(None, nt, norm(lines[j])).ratio() - 0.02 * (j - ptr[0])
            if r > best: best, bi, bj = r, i, j
    if best >= 0.40:
        used[bj] = True; ptr[0] = bj + 1; picks.append((best, texts[bi])); return bi, f'match {best:.2f} line {bj}'
    # no line expected here ("any command"): try entries not pressed yet
    key = '|'.join(texts); c = seen_count.setdefault(key, [0] * len(texts))
    i = min(range(len(texts)), key=lambda k: c[k]); c[i] += 1
    picks.append((0, texts[i])); return i, 'any->unseen'
while time.time() - t0 < MAXS:
    time.sleep(0.2)
    if p.poll() is not None: result = f'EXIT_{p.returncode}'; break
    L = read_log()
    new = L[pos:]; pos = len(L) - 1 if L and L[-1] == '' else len(L)
    if len(L) != last_n: last_n = len(L); last_growth = time.time()
    for l in new:
        m = re.match(r'.*CHOICE (\d) (.*)$', l)
        if m:
            i = int(m.group(1))
            if i == 0: block = []
            if len(block) == i: block.append(m.group(2)); block_t = time.time()
        m = re.match(r'.*load MES (\S+)', l)
        if m:
            events.append((round(time.time() - t0), m.group(1)))
            if re.match(r'(END|OVER)', m.group(1), re.I) and nshots < 40:
                nshots += 1; time.sleep(1.5); shot(f'{nshots:02d}_{m.group(1)}')
        if 'ERROR' in l: events.append((round(time.time() - t0), 'ERROR ' + l[:120]))
    if os.environ.get('PERIODIC') and time.time() - last_p > PINT and pshots < 500:
        last_p = time.time(); pshots += 1; shot(f'p{pshots:04d}')
    if NOCTRL and not block and time.time() - last_adv > 1.0:
        last_adv = time.time(); xd('mousemove', 640, 540); xd('click', 1)
    if block and time.time() - block_t > 0.6:
        i, why = choose(block)
        events.append((round(time.time() - t0), f'CHOICE pick {i} ({why}): {block[i][:40]}'))
        xd('keyup', 'Control_L'); time.sleep(0.2)
        xd('mousemove', 640, 240 + 384 + i * 18 + 9); time.sleep(0.4); xd('click', 1); time.sleep(0.5)
        shot(f'c{choices_done:03d}') if choices_done < 6 else None
        choices_done += 1; block = []
        if not NOCTRL: xd('keydown', 'Control_L')
    names = [e[1].upper().replace('.MES', '') for e in events]
    K = END.upper()
    if any(re.match(r'(OVER|END0?)%s$' % re.escape(K), n) for n in names):
        time.sleep(40); shot('final'); result = 'ENDING_REACHED'; break
    if time.time() - last_growth > 45:
        xd('mousemove', 640, 540); xd('click', 1); last_growth = time.time()
        events.append((round(time.time() - t0), 'stuck: random click'))
xd('keyup', 'Control_L'); p.kill()
open(f'{OUT}/result.txt', 'w').write(f'ending {END}: {result} choices={choices_done} elapsed={round(time.time()-t0)}\n' +
    '\n'.join(map(str, events)) + '\n')
print(open(f'{OUT}/result.txt').read())
