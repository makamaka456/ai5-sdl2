import pefile,struct,re,sys
p=pefile.PE('/tmp/kg/AI5WIN.exe'); base=0x400000
img=p.get_memory_mapped_image()
def u32(va): return struct.unpack_from('<I',img,va-base)[0]
def name_of_vt(vt):
    try:
        col=u32(vt-4); td=u32(col+12); s=img[td+8-base:td+8-base+64].split(b'\0')[0]
        return s.decode()
    except Exception: return None
# scan .rdata for vtables: dword pointing to a COL whose signature 0
res={}
rd=[s for s in p.sections if s.Name.startswith(b'.rdata')][0]
start=base+rd.VirtualAddress; end=start+rd.Misc_VirtualSize
for va in range(start,end-4,4):
    col=u32(va)
    if start<=col<end:
        try:
            if u32(col)==0:
                td=u32(col+12)
                s=img[td+8-base:td+8-base+64].split(b'\0')[0]
                if s.startswith(b'.?AV'):
                    vt=va+4; meths=[]
                    for i in range(80):
                        m=u32(vt+4*i)
                        if not(0x401000<=m<0x472000): break
                        meths.append(m)
                    if meths: res[vt]=(s.decode(),meths)
        except Exception: pass
want=sys.argv[1:]
for vt,(n,m) in sorted(res.items()):
    if not want or any(w in n for w in want):
        print(hex(vt),n,len(m),' '.join(hex(x) for x in m))
