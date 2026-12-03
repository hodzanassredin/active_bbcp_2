import ctypes, mmap, struct, os
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
b=open('ni64.bin','rb').read()
sym={}
for l in open('sym64.txt'): a,_,n=l.split(); sym[n]=int(a,16)
def stub(pre,code):
    return bytes(pre)+code+b'\xc3'
CTR=b[sym['ctr_start']:sym['ctr_end']]; GH=b[sym['gh_start']:sym['gh_end']]; CPU=b[sym['cpu_start']:sym['cpu_end']]
# rdi=st rsi=src rdx=dst : push rdx; push rsi; mov rax,rdi
ctr_stub=stub([0x52,0x56,0x48,0x89,0xF8],CTR)
gh_stub=stub([0x56,0x48,0x89,0xF8],GH)
cpu_stub=stub([],CPU)
m=mmap.mmap(-1,4096,prot=mmap.PROT_READ|mmap.PROT_WRITE|mmap.PROT_EXEC)
m.write(ctr_stub); o2=len(ctr_stub); m.write(gh_stub); o3=o2+len(gh_stub); m.write(cpu_stub)
base=ctypes.addressof(ctypes.c_char.from_buffer(m))
f_ctr=ctypes.CFUNCTYPE(None,ctypes.c_void_p,ctypes.c_void_p,ctypes.c_void_p)(base)
f_gh=ctypes.CFUNCTYPE(None,ctypes.c_void_p,ctypes.c_void_p)(base+o2)
f_cpu=ctypes.CFUNCTYPE(ctypes.c_uint)(base+o3)
print("cpuid ecx %x aes=%d pclmul=%d ssse3=%d"%(f_cpu(),(f_cpu()>>25)&1,(f_cpu()>>1)&1,(f_cpu()>>9)&1))
# round keys via cryptography? derive by own expansion
sbox=None
def expand(key):
    # use openssl-compatible expansion in python
    import itertools
    S=[0]*256
    p=q=1
    while True:
        p=p^((p<<1)&0xff)^(0x1b if p&0x80 else 0)
        q^=q<<1; q^=q<<2; q^=q<<4; q&=0xff
        if q&0x80: q^=0x09
        x=q^((q<<1|q>>7)&0xff)^((q<<2|q>>6)&0xff)^((q<<3|q>>5)&0xff)^((q<<4|q>>4)&0xff)
        S[p]=(x^0x63)&0xff
        if p==1: break
    S[0]=0x63
    nk=len(key)//4; nr=nk+6
    w=[list(key[4*i:4*i+4]) for i in range(nk)]
    rc=1
    for i in range(nk,4*(nr+1)):
        t=w[i-1][:]
        if i%nk==0:
            t=t[1:]+t[:1]; t=[S[x] for x in t]; t[0]^=rc; rc=((rc<<1)^(0x11b if rc&0x80 else 0))&0xff
        elif nk>6 and i%nk==4: t=[S[x] for x in t]
        w.append([a^b for a,b in zip(w[i-nk],t)])
    return bytes(sum(w,[])),nr
def ctr_ni(key,ctr0,data):
    rk,nr=expand(key)
    n=len(data)
    st=ctypes.create_string_buffer(512)
    st[0:len(rk)]=rk
    st[240:256]=bytes([0,1,2,3,4,5,6,7,8,9,10,11,15,14,13,12])
    st[256:272]=bytes(12)+bytes([0,0,0,1])[::-1]  # lane3 =1 as LE dword
    st[272:288]=ctr0
    st[288:292]=struct.pack('<I',nr); st[292:296]=struct.pack('<I',n)
    src=ctypes.create_string_buffer(data,n); dst=ctypes.create_string_buffer(n)
    f_ctr(ctypes.addressof(st),ctypes.addressof(src),ctypes.addressof(dst))
    return dst.raw, st.raw[272:288]
for klen in (16,24,32):
    key=os.urandom(klen); ctr0=os.urandom(12)+b'\xff\xff\xff\xfe'
    data=os.urandom(16*7)
    out,end=ctr_ni(key,ctr0,data)
    # reference: ECB encrypt counters
    e=Cipher(algorithms.AES(key),modes.ECB()).encryptor()
    ref=b''
    c=int.from_bytes(ctr0[12:],'big'); pre=ctr0[:12]
    for i in range(7):
        ks=e.update(pre+((c+i)&0xffffffff).to_bytes(4,'big'))
        ref+=bytes(a^b for a,b in zip(ks,data[16*i:16*i+16]))
    print("ctr",klen,out==ref, end[12:]==((c+7)&0xffffffff).to_bytes(4,'big'))
def gmul(x,y):
    R=0xE1<<120; z=0; v=y
    for i in range(128):
        if (x>>(127-i))&1: z^=v
        v=(v>>1)^R if v&1 else v>>1
    return z
def gh_ni(h,y,data):
    st=ctypes.create_string_buffer(64)
    st[0:16]=h; st[16:32]=y; st[32:48]=bytes(range(15,-1,-1)); st[48:52]=struct.pack('<I',len(data))
    d=ctypes.create_string_buffer(data,len(data))
    f_gh(ctypes.addressof(st),ctypes.addressof(d))
    return st.raw[16:32]
for n in (1,2,5,33):
    h=os.urandom(16); y=os.urandom(16); data=os.urandom(16*n)
    yy=int.from_bytes(y,'big'); H=int.from_bytes(h,'big')
    for i in range(n): yy=gmul(yy^int.from_bytes(data[16*i:16*i+16],'big'),H)
    print("ghash",n,gh_ni(h,y,data)==yy.to_bytes(16,'big'))
