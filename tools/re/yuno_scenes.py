#!/usr/bin/env python3
# YU-NO 회상 장면표 만들기: 대본 풀이 -> src/yuno_scenes.h (설명: docs/replay-ko.md 6장)
# 사용: yuno_scenes.py <대본 풀이 폴더(파일 이름 = 대본 이름, 확장자 없음)> z73_04:2470 > src/yuno_scenes.h
#   대본 풀이: vMES.ARC를 arcdump로 꺼내 `CP949=1 mesdis yuno NAME.MES > NAME`
#   뒤의 "대본:그림"은 대표 그림을 손으로 정한 것
import sys,re,glob,os,functools,collections
D=sys.argv[1]+'/'
T={os.path.basename(f):open(f).read().split('\n') for f in glob.glob(D+'*')}
@functools.lru_cache(None)
def info(n):
    lab={};J=[]
    for k,l in enumerate(T[n]):
        if l[:2]=='L_': lab[l.split(':')[0]]=k
    for k,l in enumerate(T[n]):
        if l.startswith('\tjz '):
            a,b=l[4:].rstrip(';').rsplit(' ',1); J.append((k,lab.get(b,0),a))
    return J
def cond(n,i): return [a for k,e,a in info(n) if k<i<e and a not in('1',) and '2000 +' not in a]
def cgs(s):
    o=[]
    for n in s:
        for l in T[n]:
            m=re.match(r'\t"\s*(\w+)";',l) if n in('SP_CG1','SP_CG2') else None
            if m and re.match(r'^\d{4}\w*$',m[1]) and m[1].lower() not in o:o.append(m[1].lower())
    return o
C1=cgs(['SP_CG1']);C2=cgs(['SP_CG2'])
S=collections.defaultdict(list)
for n in T:
    if n.startswith(('SP_','MUSIC','ONGAKU','DEMO','MENU','CROG','SAVER')): continue
    for i,l in enumerate(T[n]):
        m=re.search(r'load_image\("([^"]+)\.gp',l)
        if m:S[m[1].lower()].append((n,i))
def base(n): return re.sub(r'_\d+[A-Z]?$','',n)
def isscene(n): return base(n)!=n or n in('OPEN','B2END','C_END','DA1706_B','B2END2','END') 
def sig(n,i):
    "unit key"
    c=[x for x in cond(n,i)]
    if isscene(n): return (n,'')
    c=[x for x in c if x!='var4[1] == 1']
    return (n,c[0] if c else '')
U=collections.defaultdict(list)
for c in C1+C2:
    for n,i in S[c]:
        if n.startswith('WARP') or re.match(r'^[AB]\d\dI$|^\d\dI',n): continue
        k=sig(n,i)
        if not k[1] and not isscene(n): continue
        if 'var16[2' in k[1]: continue
        if c not in U[k]: U[k].append(c)
def spk(n,a=0,b=None):
    C=collections.Counter()
    for l in T[n][a:b]:
        m=re.match(r'\t"【([^】]+)】',l)
        if m and m[1] not in('타쿠야',):C[m[1].replace('　','')]+=1
    return C
G=['에리코','미츠키','아유미','미오','칸나','카오리','이세계','그 밖']
# 장면 고르기: CG를 빠짐없이 덮는 대본(자동) + 분류(말하는 사람 수로 정하고 손으로 다듬음)
# 시작 때 더 필요한 것: N:V = var4, iN = 아이템 N, uN = 아이템 N을 바로 씀, kN:V = 장면 동안 var4[N]이 V보다 작아지지 않게(정답 수)
EXTRA={'C02_01':'390:1','C_END':'i1','D08_02':'i6','D_A17_06':'u3','D_A17_01':'i3','D_A17_03':'i3','D_A17_05':'i3','F20_02':'u17','F28_03':'i8,i9','D_B12_03':'i8','32_04':'k340:4','D_A17_02':'594:1,i3'}
OUT=[
(1,'OPEN'),(1,'16_02'),(1,'08_01'),(1,'08_05'),(1,'31_06'),(1,'32_04'),(1,'C09_03'),(1,'C09_04B'),(1,'Z75_02A'),
(2,'08_04'),(2,'30_02'),(2,'30_03'),(2,'30_04'),(2,'09_04'),(2,'D24_02'),(2,'B2END'),
(3,'01_01'),(3,'P02_2'),(3,'P22_4'),(3,'24_03'),(3,'02_03'),(3,'C02_01'),(3,'C02:421'),(3,'C24_03'),(3,'C28_03'),(3,'C02_05'),(3,'C02_06'),(3,'C02_08'),(3,'C_END'),
(4,'D08_02'),(4,'D22:474'),(4,'D25_01B'),(4,'D13_01'),(4,'D22_03'),(4,'D09_03'),(4,'D09_04'),(4,'D_A17_01'),(4,'D_A17_02'),(4,'D_A17_03'),(4,'D_A17_05'),(4,'D_A17_06'),(4,'D_C17_01'),
(5,'F18:617'),(5,'F09_03'),(5,'F23_03'),(5,'E05:619'),(5,'E15_04'),(5,'E15_03'),(5,'F28_03'),(5,'F28_04'),
(6,'C07:445'),(6,'C07:362'),(6,'C28_01'),(6,'F20_02'),(6,'C28_04'),(6,'C36_03'),(6,'F37_01'),
(7,'Z51:'),(7,'Z51_01'),(7,'Z52_03'),(7,'Z54_05'),(7,'Z54_07'),(7,'Z55:793'),(7,'Z56_01'),(7,'Z57_01'),(7,'Z57_03'),(7,'Z60_02'),(7,'Z61_03'),(7,'Z64_01'),(7,'Z64_02'),(7,'Z67_01'),(7,'Z67_03'),(7,'Z71_01'),(7,'Z73_02'),(7,'Z73_04'),(7,'Z74:'),(7,'Z75_01'),(7,'Z77_01'),(7,'END'),
(8,'P22_3'),(8,'25_01'),(8,'C27_04'),(8,'D_B12_03'),
]
rows=[]
for g,x in OUT:
    n,_,v=x.partition(':')
    ks=[k for k in U if k[0]==n and (not v or 'var4[%s]'%v in k[1])]
    if ':' in x and not v: ks=[k for k in ks if k[1]=='var4[0] == 0']
    if len(ks)!=1: print('??',x,ks,file=sys.stderr); continue
    k=ks[0]
    vs=','.join('%s:%s'%m for m in re.findall(r'var4\[(\d+)\] == ([1-9]\d*)',k[1]) if m[0]!='1')
    vs=','.join(x for x in (vs,EXTRA.get(n,'')) if x)
    rows.append((g,n.lower(),U[k],vs,0 if isscene(n) else 1))
# 대표 그림: 다른 장면과 겹치지 않는 것 우선
use=collections.Counter(c for r in rows for c in r[2])
taken=set();FIXCG=dict(l.split(':') for l in sys.argv[2:])
print('''// 자동으로 만든 표 (tools/re/yuno_scenes.py). 손으로 고치지 말 것
// { 묶음(1~8), 대본, 대표 그림, 0, 0, 0, 0, "시작 상태(N:V 변수, iN 아이템, uN 아이템 바로 쓰기, kN:V 최솟값 유지)", 도착 사건(장소 대본: 자유 조작 차례가 되면 끝) }
static const struct replay_scene yuno_scenes[] = {''')
for g,n,c,v,e in rows:
    key=n
    best=FIXCG.get(key) or sorted(c,key=lambda x:(x in taken,use[x]))[0]
    taken.add(best)
    print('\t{ %d, "%s", "%s", 0, 0, 0, 0, "%s", %s }, // %s'%(g,n,best,v,'true' if e else 'false',' '.join(c)))
print('};')
