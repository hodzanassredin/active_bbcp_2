import ctypes, mmap, os, random, struct
b=open('m64.bin','rb').read()
# stub: mov rax,rdi; code; ret
stub=bytes([0x48,0x89,0xF8])+b+b'\xc3'
m=mmap.mmap(-1,4096,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC); m.write(stub)
f=ctypes.CFUNCTYPE(None,ctypes.c_void_p)(ctypes.addressof(ctypes.c_char.from_buffer(m)))
def limbs(x,n): return [(x>>(32*i))&0xffffffff for i in range(n)]
def run(n,p,a,bv):
    n0=(-pow(p,-1,1<<32))%(1<<32)
    ws=(ctypes.c_uint32*324)()
    ws[0]=n; ws[1]=n0
    for i,v in enumerate(limbs(p,n)): ws[2+i]=v
    for i,v in enumerate(limbs(a,n)): ws[66+i]=v
    for i,v in enumerate(limbs(bv,n)): ws[130+i]=v
    f(ctypes.addressof(ws))
    t=sum(ws[194+i]<<(32*i) for i in range(2*n+1))
    R=1<<(32*n)
    mm=((a*bv)%R*((-pow(p,-1,R))%R))%R
    ref=a*bv+mm*p
    return t==ref
ok=True
for n in (1,2,4,6,8,12,16,32,48,64):
    for _ in range(100):
        p=random.getrandbits(32*n)|1|(1<<(32*n-1))
        a=random.randrange(p); bv=random.randrange(p)
        if not run(n,p,a,bv): ok=False; print("FAIL",n); break
print("ok" if ok else "bad")
