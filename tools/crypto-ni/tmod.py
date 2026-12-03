# Проверка mod.S (ModAdd/ModSub по 12 разрядов) против Python.
import ctypes, mmap, struct, os, subprocess, random
b = open('d64.bin', 'rb').read()
nm = subprocess.run(['nm', 'd64.o'], capture_output=True, text=True).stdout
sym = {l.split()[2]: int(l.split()[0], 16) for l in nm.splitlines() if len(l.split()) == 3}
m = mmap.mmap(-1, 8192, prot=mmap.PROT_READ | mmap.PROT_WRITE | mmap.PROT_EXEC)
stubs = {}
off = 0
for n in ('modadd', 'modsub'):
    code = bytes([0x48, 0x89, 0xF8]) + b[sym[n + '_start']:sym[n + '_end']] + b'\xc3'
    m.seek(off); m.write(code); stubs[n] = off; off += (len(code) + 15) // 16 * 16
base = ctypes.addressof(ctypes.c_char.from_buffer(m))
F = {n: ctypes.CFUNCTYPE(None, ctypes.c_void_p)(base + o) for n, o in stubs.items()}
buf = ctypes.create_string_buffer(288)
def limbs(x): return struct.pack('<12I', *[(x >> (32 * i)) & 0xffffffff for i in range(12)])
def val(bs): return sum(v << (32 * i) for i, v in enumerate(struct.unpack('<12I', bs)))
for bits, p in ((256, 2**256 - 2**224 + 2**192 + 2**96 - 1), (384, 2**384 - 2**128 - 2**96 + 2**32 - 1)):
    for _ in range(2000):
        a = random.randrange(p); bb = random.randrange(p)
        if _ % 7 == 0: a = p - 1; bb = random.choice([p - 1, 1, 0])
        buf[0:48] = limbs(p); buf[48:96] = limbs(a); buf[96:144] = limbs(bb)
        F['modadd'](ctypes.addressof(buf)); assert val(buf.raw[240:288]) == (a + bb) % p
        buf[0:48] = limbs(p); buf[48:96] = limbs(a); buf[96:144] = limbs(bb)
        F['modsub'](ctypes.addressof(buf)); assert val(buf.raw[240:288]) == (a - bb) % p
print('mod asm ok')
