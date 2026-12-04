#!/usr/bin/env python3
"""Эталон LMS/HSS (RFC 8554) на Python: ключи из SEED и I (приложение A), дерево, подпись, проверка.
Используется make-lms-sign.py для расчёта векторов; сам эталон сверен с приложением F RFC 8554."""
import hashlib

H = lambda *a: hashlib.sha256(b''.join(a)).digest()
def u32(v): return v.to_bytes(4, 'big')
def u16(v): return v.to_bytes(2, 'big')
DPBLC, DMESG, DLEAF, DINTR = b'\x80\x80', b'\x81\x81', b'\x82\x82', b'\x83\x83'

OTS = {1: (1, 265, 7), 2: (2, 133, 6), 3: (4, 67, 4), 4: (8, 34, 0)}
LMS = {5: 5, 6: 10, 7: 15, 8: 20, 9: 25}

def coef(s, i, w):
    per = 8 // w
    return (s[i // per] >> (8 - (w * (i % per) + w))) & ((1 << w) - 1)

def ots_sk(I, q, SEED, typ):
    w, p, ls = OTS[typ]
    return [H(I, u32(q), u16(i), b'\xff', SEED) for i in range(p)]

def ots_chain(I, q, x, i, a, b):
    tmp = x
    for j in range(a, b):
        tmp = H(I, u32(q), u16(i), bytes([j]), tmp)
    return tmp

def ots_pk(I, q, x, typ):
    w, p, ls = OTS[typ]
    y = [ots_chain(I, q, x[i], i, 0, (1 << w) - 1) for i in range(p)]
    return H(I, u32(q), DPBLC, *y)

def ots_msg(I, q, C, msg, typ):
    w, p, ls = OTS[typ]
    qc = H(I, u32(q), DMESG, C, msg)
    cs = sum((1 << w) - 1 - coef(qc, i, w) for i in range(32 * 8 // w))
    cs = (cs << ls) & 0xFFFF
    return qc + u16(cs)

def ots_sign(I, q, x, C, msg, typ):
    w, p, ls = OTS[typ]
    qc = ots_msg(I, q, C, msg, typ)
    y = [ots_chain(I, q, x[i], i, 0, coef(qc, i, w)) for i in range(p)]
    return u32(typ) + C + b''.join(y)

def ots_pk_from_sig(I, q, sig, msg, typ):
    w, p, ls = OTS[typ]
    C = sig[4:36]
    qc = ots_msg(I, q, C, msg, typ)
    y = [ots_chain(I, q, sig[36 + 32 * i:68 + 32 * i], i, coef(qc, i, w), (1 << w) - 1) for i in range(p)]
    return H(I, u32(q), DPBLC, *y)

class Tree:
    def __init__(self, ltyp, otyp, I, SEED):
        self.ltyp, self.otyp, self.I, self.SEED = ltyp, otyp, I, SEED
        self.h = LMS[ltyp]
    def leaf(self, q):
        return H(self.I, u32((1 << self.h) + q), DLEAF, ots_pk(self.I, q, ots_sk(self.I, q, self.SEED, self.otyp), self.otyp))
    def node(self, r, t):
        """узел на высоте t с индексом r"""
        if t == 0: return self.leaf(r)
        return H(self.I, u32((1 << (self.h - t)) + r), DINTR, self.node(2 * r, t - 1), self.node(2 * r + 1, t - 1))
    def root(self): return self.node(0, self.h)
    def auth(self, q):
        return [self.node((q >> j) ^ 1, j) for j in range(self.h)]
    def pubkey(self): return u32(self.ltyp) + u32(self.otyp) + self.I + self.root()
    def sign(self, q, msg, C):
        return u32(q) + ots_sign(self.I, q, ots_sk(self.I, q, self.SEED, self.otyp), C, msg, self.otyp) + u32(self.ltyp) + b''.join(self.auth(q))

def lms_verify(pub, msg, sig):
    ltyp = int.from_bytes(pub[0:4], 'big'); otyp = int.from_bytes(pub[4:8], 'big')
    if ltyp not in LMS or otyp not in OTS: return False
    h = LMS[ltyp]; w, p, ls = OTS[otyp]
    I = pub[8:24]; K = pub[24:56]
    ol = 4 + 32 + 32 * p
    if len(sig) != 4 + ol + 4 + 32 * h: return False
    q = int.from_bytes(sig[0:4], 'big')
    if q >= (1 << h): return False
    if sig[4:8] != u32(otyp) or sig[4 + ol:8 + ol] != u32(ltyp): return False
    node = H(I, u32((1 << h) + q), DLEAF, ots_pk_from_sig(I, q, sig[4:4 + ol], msg, otyp))
    r = (1 << h) + q
    for j in range(h):
        a = sig[8 + ol + 32 * j:40 + ol + 32 * j]
        node = H(I, u32(r >> 1), DINTR, node, a) if r & 1 else H(I, u32(r >> 1), DINTR, a, node)
        r >>= 1
    return node == K
