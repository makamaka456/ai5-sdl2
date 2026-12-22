#!/usr/bin/env python3
# 동급생2 회상 장면표 만들기: mesdis로 푼 대본 → src/doukyuusei2_scenes.h
# 사용: dk2_scenes.py <대본 풀이 폴더(NAME.MES.txt)> > src/doukyuusei2_scenes.h
#   대본 풀이: HMES.ARC를 arcdump로 꺼내 `mesdis doukyuusei2 NAME.MES > NAME.MES.txt`
import re,sys,glob,os,functools,collections
D=sys.argv[1]+'/'
T={os.path.basename(f)[:-8]:open(f,errors='replace').read().split('\n') for f in glob.glob(D+'*.txt')}
@functools.lru_cache(None)
def info(n):
    lab={};J=[]
    for k,l in enumerate(T[n]):
        if l[:2]=='L_': lab[l.split(':')[0]]=k
    for k,l in enumerate(T[n]):
        if l.startswith('\tjz '):
            a,b=l[4:].rstrip(';').rsplit(' ',1); J.append((k,lab.get(b,0),a))
    return J
def cond(n,i): return [a for k,e,a in info(n) if k<i<e]
E=collections.defaultdict(list)
for m,L in T.items():
    for i,l in enumerate(L):
        if 'jump("' in l or 'call("' in l:
            x=re.search(r'(jump|call)\("([^"]+)\.mes"',l,re.I)
            if x:E[x[2].upper()].append((m,i,x[1]))
def nosz(s): return re.sub(r'\s+','',s)
PRE=['MISAKO','MISA','AZUMI','KOZUE','IZUMI','MIREI','MISATO','KAREN','MINORI','SACHI','TOMOMI','YOUKO','KUMIKO','YUI','SAKURA']
EV=re.compile(r'^(MISAKO|SAKURA|MISA|AZUMI|KOZUE|IZUMI|MIREI|MISATO|SACHI|TOMOMI|YOUKO|KAREN|HIROKO|MINORI|KUMIKO|YUI)\d*$|^TRAVEL1$')
LOC={'63A':'','39':'559','45A':'899','41_SUB':'1528','14:r08':'1723','14:r07':'1724','62':'188','02':'320','05':'633','06':'633','07':'633','09A':'','39_SUB':'353','41:q08':'1574','41:r03':'1607'}
SKIP=re.compile(r'(_S|_X|_Y|_Z|SPE|_SPE)$|^(START|ENDING|TRAVEL$|S\d+$)')
sec=None;S={}
for l in T['GIRL']:
    m=re.search(r'jz var16\[18\] == (\d+) L',l)
    if m: sec=int(m[1]);S[sec]=[]
    m=re.search(r'load_image\("([^"]+)\.gp8"',l)
    if m and sec and re.match(r'^[a-z]\d\d[a-z]?$',m[1]) and m[1] not in S[sec]: S[sec].append(m[1])
idx=collections.defaultdict(list)
for n in sorted(T):
    if n in('GIRL','GIRLSPE'): continue
    for i,l in enumerate(T[n]):
        if 'load_image("' in l:
            g=l.split('"')[1].lower()[:-4]
            if n not in [x[0] for x in idx[g]]: idx[g].append((n,i))
def parse(cs):
    s='&&'.join(nosz(c).replace('(','').replace(')','') for c in cs)
    lo={7:0,19:0};hi={7:9999,19:9999};eq={};ne=collections.defaultdict(set);V={}
    for t in re.split(r'&&|\|\|',s):
        m=re.match(r'^var16\[(7|19)\]([<>=!]+)(\d+)$',t)
        if m:
            k,o,v=int(m[1]),m[2],int(m[3])
            if o=='==': eq.setdefault(k,v)
            elif o=='>': lo[k]=max(lo[k],v)
            elif o=='<': hi[k]=min(hi[k],v)
            elif o=='!=': ne[k].add(v)
        m=re.match(r'^var4\[(\d+)\]([<>=!]+)(\d+)$',t)
        if m:
            k,o,v=int(m[1]),m[2],int(m[3])
            if o=='==' and v: V.setdefault(k,v)
            elif o=='!=' and v==0: V.setdefault(k,1)
            elif o=='>': V.setdefault(k,v+1)
    return lo,hi,eq,ne,V
DAYS=list(range(1222,1232))+list(range(1301,1308))
def pick(cs):
    lo,hi,eq,ne,V=parse(cs)
    d=eq.get(7)
    if d is None and (lo[7] or hi[7]<9999):
        # 해가 바뀌는 비교: 1230 다음이 1301
        c=[x for x in DAYS if lo[7]<x<hi[7] and x not in ne[7]]; d=c[len(c)//4] if c else None
    t=None
    if lo[19] or hi[19]<9999:
        a=lo[19] or 700; b=hi[19] if hi[19]<9999 else 2300
        ts=[h*100+m for h in range(24) for m in (0,30,40,50) if a<h*100+m<b]
        t=ts[len(ts)//2] if ts else (a//100+1)*100
    return d,t,V
SETS=collections.defaultdict(list)
for n in T:
    if SKIP.search(n) : continue
    for i,l in enumerate(T[n]):
        m=re.match(r'\tvar4\[(\d+)\] = (\d+);',l)
        if m and m[2]!='0': SETS[int(m[1])].append((n,i))
def entry(n,depth=0,seen=()):
    d=t=None;V={}
    if depth>8: return d,t,V
    for m,i,k in E[n]:
        if m in seen or SKIP.search(m): continue
        c=cond(m,i); d,t,v=pick(c)
        if EV.match(m) and m!=n:
            d2,t2,_=entry(m,depth+1,seen+(n,)); d=d or d2; t=t or t2
            v={a:b for a,b in v.items() if a>=100}
        elif m.startswith('TOWN') or m.startswith('GAKKO'):
            for q in v:
                for sn,si in SETS[q]:
                    if sn[:4]=='TOWN': continue
                    d2,t2,_=pick(cond(sn,si))
                    if d2 is None and EV.match(sn): d2,t2,_=entry(sn,depth+1,seen+(n,))
                    if d2: d=d or d2; break
                if d: break
        V={a:b for a,b in v.items() if a>=100}
        for j in range(i-1,max(0,i-12),-1):
            x=re.match(r'\tvar4\[(\d+)\] = ([1-9]\d*);',T[m][j])
            if not x and not T[m][j].startswith('\tvar') : break
            if x and int(x[1])>=100: V.setdefault(int(x[1]),int(x[2]))
        if d: break
    return d,t,V
# 장소 대본: 목표 장면보다 앞에서 같은 날짜·시각에 걸리는 다른 사건은 본 것으로 표시
def suppress(n,target,d,t,V,heap):
    V=dict(V)
    tgt=set(re.findall(r'var4\[(\d+)\] == 0','&&'.join(cond(n,target))))
    for _ in range(30):
        hit=False
        # 장소 대본은 사건을 하위 대본(39_SUB 등)에도 나눠 담음
        for m,k,e,a in [(n,)+x for x in info(n)]+([(n+'_SUB',)+x for x in info(n+'_SUB')] if n in('39','41') else []):
            if m==n and (k>=target or e>target) or e-k<3 or cond(m,k): continue
            x=re.sub(r'var4\[(\d+)\]',lambda m:str(V.get(int(m[1]),0)),a)
            x=re.sub(r'var16\[(\d+)\]',lambda m:{'7':str(d),'19':str(t+15),'4':str(dow(d)),'12':'5000'}.get(m[1],str(heap)),x)
            x=x.replace('&&',' and ').replace('||',' or ')
            try: ok=eval(x)
            except Exception: continue
            g=[q for q in re.findall(r'var4\[(\d+)\] == 0',a) if q not in tgt and int(q)>=100]
            if ok and g: V[int(g[-1])]=1; hit=True
        if not hit: break
    return V
def dow(d): return ((d-1222) if d<1300 else (d-1301+10))%7
out=[]
for g,cgs in S.items():
    p=PRE[g-1]; done=[]
    for cg in cgs:
        c=[(n,i) for n,i in idx[cg] if not SKIP.search(n)]
        own=[x for x in c if re.match(r'^%s\d*$'%p,x[0])]
        oth=sorted([x for x in c if EV.match(x[0])],key=lambda x:x[0]!='TRAVEL1')
        loc=[x for x in c if x[0] in LOC or x[0]+':'+cg in LOC]
        for n,i in (own or oth[:1] or loc[:1]):
            key=(n,cg) if n in('41','14') else n
            if key in done: continue
            done.append(key)
            e=0
            if EV.match(n): d,t,V=entry(n)
            else:
                d,t,V=pick(cond(n,i)); ev=LOC.get(n,LOC.get(n+':'+cg)); e=int(ev or 0)
                if n=='62': V[50]=1
            out.append((g,n,cg,d or 1224,t or 1400,e,V,i))
        if cg in ('o01',) and not own: out.append((g,'S22',cg,1224,1400,0,{},0))
        if not (own or oth or loc) : print('// 없음',g,cg,idx[cg],file=sys.stderr)
for g,cg,v in ((5,'f05','1104:1,910:3'),(7,'i04','1104:5'),(11,'o05','1104:1,1243:1'),(12,'p01','1104:7'),(14,'r01','1104:1,1497:1')):
    out.append((g,'ONSEN',cg,1230,2030,0,dict(tuple(map(int,x.split(':'))) for x in v.split(',')),0))
# 대본 조건만으로는 날짜를 알 수 없는 장면 (앞뒤 장면의 날짜로 정함)
FIX={'travel1':(1229,730),'izumi11':(1230,2130),'izumi12':(1230,2130),'sachi1':(1230,2130),'sachi2':(1230,2130),'sachi3':(1230,2130),'sachi4':(1230,2130),'sachi5':(1230,2130),
 'tomomi5':(1230,2130),'youko5':(1230,2130),'yui1':(1230,2130),'kozue16':(1227,2000),'misato3':(1302,1000),'misato5':(1302,1000),'misato6':(1302,1000),'misato7':(1302,1000),'misato8':(1302,1000),
 'sachi7':(1304,2000),'sachi9':(1304,2000),'tomomi9':(1304,1730),'tomomi10':(1304,2000),'tomomi11':(1304,2000),'tomomi12':(1304,2000),
 'kumiko3':(1303,2130),'41q08':(1304,1200),'yui7':(1229,2000),'youko7':(1305,2030),'youko8':(1305,2030),'14r08':(1305,2200),'yui8':(1305,2200),'14r07':(1305,2330),'yui9':(1305,2330),'yui10':(1305,2330),
 'misako4':(1224,1000),'63a':(1224,1500),'05':(1229,1230)}
# 앞 사건에서 켜져 있어야 대화가 비지 않거나 다음 장면으로 이어지는 변수
# (1497/910/1243 = 여행에 같이 온 사람, 840 = 미레이 진행)
EXTRA={'sachi2':{1497:1},'travel1':{1497:1,1067:1},'azumi1':{402:1},'azumi6':{402:1,406:1},'azumi9':{402:1},'azumi11':{428:1,437:1},'azumi12':{428:1},
 '45a':{840:3},'mirei4':{840:3},'mirei5':{840:3},'minori3':{681:1},'minori5':{210:1,681:1}}
HEAP={'14r08':'h39:1305','14r07':'h39:1305','41q08':'h38:1303','youko7':'h39:1305','kumiko3':'h38:1303','tomomi9':'h39:1304'}
def fix(x):
    g,n,cg,d,t,e,V,i=x; k=n.lower(); f=FIX.get(k) or FIX.get(k+cg)
    if f: d,t=f
    V={**V,**EXTRA.get(k,{})}
    if i and not EV.match(n) and n!='63A': V=suppress(n,i,d,t,V,int((HEAP.get(k+cg) or 'h:0').split(':')[1]))
    return (g,k,cg,d,t,e,','.join([f'{a}:{b}' for a,b in sorted(V.items())]+([HEAP.get(k) or HEAP.get(k+cg)] if HEAP.get(k) or HEAP.get(k+cg) else [])))
# 같은 인물 안에서는 CG 순서 유지
o=[]
for g in S:
    r=[x for x in out if x[0]==g]; r.sort(key=lambda x:S[g].index(x[2]) if x[2] in S[g] else 99)
    # 그 인물의 이벤트 대본은 번호 순서로
    own=lambda x:re.match(r'^%s(\d*)$'%PRE[g-1],x[1])
    q=iter(sorted([x for x in r if own(x)],key=lambda x:int(own(x)[1] or 0)))
    o+=[next(q) if own(x) else x for x in r]
# 대표 그림: 그 대본이 실제로 부르는 감상 CG 중 앞 장면이 안 쓴 첫 그림
used=set(); o2=[]
for x in o:
    g,n,cg=x[:3]
    if EV.match(n):
        mine=[c for i,c in sorted((i,c) for c in S[g] for m,i in idx[c] if m==n)]
        cg=next((c for c in mine if (g,c) not in used),cg)
    used.add((g,cg)); o2.append((g,n,cg)+tuple(x[3:]))
o=o2
print('// tools/re/dk2_scenes.py가 대본에서 뽑은 표 (손으로 고치지 말 것)')
print('// { 인물(Girls Room 번호), 대본, 대표 그림, 날짜, 요일, 시각, 끝 표시 변수, "변수:값,..." }')
print('static const struct replay_scene nanpa2_scenes[] = {')
for g,n,cg,d,t,e,V in map(fix,o):
    print('\t{ %d, "%s", "%s", %d, %d, %d, %d, "%s" },'%(g,n,cg,d,dow(d),t,e,V))
print('};')
