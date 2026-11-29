#!/usr/bin/env python3
# 두 AI5WIN 실행 파일의 가상함수표를 기계어 유사도로 비교한다 (N1-2에서 노노무라↔꽃과뱀 비교에 씀).
# usage: fncmp.py A.exe vtableA nA B.exe vtableB nB
#   예) fncmp.py nonomura/AI5WIN.exe 0x4517d8 30 hanahebi/HH2D.exe 0x4aba58 32
import sys, struct, re, difflib, pefile, capstone
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
def load(p):
    pe = pefile.PE(p); return pe.get_memory_mapped_image(), pe.OPTIONAL_HEADER.ImageBase
def seq(d, b, a):
    out = []
    for ins in md.disasm(d[a - b:a - b + 0x4000], a):
        if ins.mnemonic == 'int3': break
        out.append(ins.mnemonic + ' ' + re.sub(r'0x[0-9a-f]+', 'N', ins.op_str))
    return out
def vt(d, b, a, n): return [struct.unpack_from('<I', d, a - b + k * 4)[0] for k in range(n)]
Ad, Ab = load(sys.argv[1]); Bd, Bb = load(sys.argv[4])
av = vt(Ad, Ab, int(sys.argv[2], 16), int(sys.argv[3])); bv = vt(Bd, Bb, int(sys.argv[5], 16), int(sys.argv[6]))
bs = {j: seq(Bd, Bb, v) for j, v in enumerate(bv)}
for k, a in enumerate(av):
    s = seq(Ad, Ab, a)
    r, j = max((difflib.SequenceMatcher(None, s, bs[j], autojunk=False).ratio(), j) for j in bs)
    print('A +%#04x %06x (%d) -> B +%#04x %06x %.2f' % (k * 4, a, len(s), j * 4, bv[j], r))
