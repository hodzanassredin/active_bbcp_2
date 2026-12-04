#!/usr/bin/env python3
"""Эталон XMSS и XMSS^MT (RFC 8391, SHA2-256, n = 32, w = 16) на Python: ключи, дерево, подпись, проверка.

Используется make-xmss.py для расчёта векторов. Сверен с векторами Botan
(src/tests/data/pubkey/xmss_sig.vec — сгенерированы эталонной реализацией авторов XMSS) и с сертификатами
RFC 9802 (приложения B и C: XMSS_SHA2_10_256 и XMSSMT_SHA2_20/2_256).

У XMSS и XMSS^MT свои реестры OID с пересекающимися значениями, поэтому набор задаётся парой (вид, OID)."""
import hashlib

N = 32
W = 16
LEN1 = 64
LEN2 = 3
LEN = 67

XMSS_SETS = {1: (10, 1), 2: (16, 1), 3: (20, 1)}
XMSSMT_SETS = {1: (20, 2), 2: (20, 4), 3: (40, 2), 4: (40, 4), 5: (40, 8),
               6: (60, 3), 7: (60, 6), 8: (60, 12)}


def sha(b):
    return hashlib.sha256(b).digest()


def u32(v):
    return v.to_bytes(4, 'big')


def params(kind, oid):
    table = XMSS_SETS if kind == 'xmss' else XMSSMT_SETS
    if oid not in table:
        raise ValueError('unknown set %s/%d' % (kind, oid))
    return table[oid]


def idx_bytes(h, d):
    return 4 if d == 1 else (h + 7) // 8


class Adrs:
    def __init__(self, layer=0, tree=0, typ=0, a4=0, a5=0, a6=0, a7=0):
        self.w = [layer, tree >> 32, tree & 0xFFFFFFFF, typ, a4, a5, a6, a7]

    def copy(self):
        a = Adrs()
        a.w = list(self.w)
        return a

    def bytes(self):
        return b''.join(u32(x) for x in self.w)


def to_byte(v, n=N):
    return v.to_bytes(n, 'big')


def prf(seed, a, km):
    b = a.copy()
    b.w[7] = km
    return sha(to_byte(3) + seed + b.bytes())


def prf_keygen(sk_seed, seed, a):
    b = a.copy()
    b.w[7] = 0
    return sha(to_byte(4) + sk_seed + seed + b.bytes())


def chain(seed, a, x, i, s):
    tmp = x
    for j in range(i, i + s):
        a.w[6] = j
        key = prf(seed, a, 0)
        bm = prf(seed, a, 1)
        tmp = sha(to_byte(0) + key + bytes(p ^ q for p, q in zip(tmp, bm)))
    return tmp


def base_w(m, out_len):
    return [(m[i // 2] >> 4) if i % 2 == 0 else (m[i // 2] & 15) for i in range(out_len)]


def wots_msg(m):
    d = base_w(m, LEN1)
    cs = sum(15 - x for x in d) << 4
    return d + base_w(cs.to_bytes(2, 'big'), LEN2)


def wots_sk(sk_seed, seed, a):
    out = []
    for i in range(LEN):
        b = a.copy()
        b.w[5] = i
        b.w[6] = 0
        b.w[7] = 0
        out.append(prf_keygen(sk_seed, seed, b))
    return out


def wots_pk(sk_seed, seed, a):
    sk = wots_sk(sk_seed, seed, a)
    out = []
    for i in range(LEN):
        b = a.copy()
        b.w[5] = i
        out.append(chain(seed, b, sk[i], 0, 15))
    return out


def wots_sign(sk_seed, seed, a, m):
    sk = wots_sk(sk_seed, seed, a)
    d = wots_msg(m)
    out = []
    for i in range(LEN):
        b = a.copy()
        b.w[5] = i
        out.append(chain(seed, b, sk[i], 0, d[i]))
    return out


def wots_pk_from_sig(sig, seed, a, m):
    d = wots_msg(m)
    out = []
    for i in range(LEN):
        b = a.copy()
        b.w[5] = i
        out.append(chain(seed, b, sig[i], d[i], 15 - d[i]))
    return out


def rand_hash(left, right, seed, a):
    key = prf(seed, a, 0)
    b0 = prf(seed, a, 1)
    b1 = prf(seed, a, 2)
    m = bytes(p ^ q for p, q in zip(left, b0)) + bytes(p ^ q for p, q in zip(right, b1))
    return sha(to_byte(1) + key + m)


def ltree(pk, seed, a):
    pk = list(pk)
    l = len(pk)
    t = 0
    while l > 1:
        for i in range(l // 2):
            b = a.copy()
            b.w[5] = t
            b.w[6] = i
            pk[i] = rand_hash(pk[2 * i], pk[2 * i + 1], seed, b)
        if l % 2 == 1:
            pk[l // 2] = pk[l - 1]
        l = (l + 1) // 2
        t += 1
    return pk[0]


def tree_hash(sk_seed, seed, layer, tree, t, start=0):
    """узел высоты t, покрывающий листья [start, start + 2^t)"""
    if t == 0:
        return ltree(wots_pk(sk_seed, seed, Adrs(layer, tree, 0, start)), seed, Adrs(layer, tree, 1, start))
    return rand_hash(tree_hash(sk_seed, seed, layer, tree, t - 1, start),
                     tree_hash(sk_seed, seed, layer, tree, t - 1, start + (1 << (t - 1))),
                     seed, Adrs(layer, tree, 2, 0, t - 1, start >> t))


def tree_sig(sk_seed, seed, layer, tree, idx, m, h):
    auth = [tree_hash(sk_seed, seed, layer, tree, j, ((idx >> j) ^ 1) << j) for j in range(h)]
    return b''.join(wots_sign(sk_seed, seed, Adrs(layer, tree, 0, idx), m)) + b''.join(auth)


def root_from_sig(sig, seed, layer, tree, idx, m, h):
    node = ltree(wots_pk_from_sig([sig[i * N:(i + 1) * N] for i in range(LEN)], seed,
                                  Adrs(layer, tree, 0, idx), m), seed, Adrs(layer, tree, 1, idx))
    for k in range(h):
        a = sig[LEN * N + k * N: LEN * N + (k + 1) * N]
        b = Adrs(layer, tree, 2, 0, k, idx >> (k + 1))
        if (idx >> k) % 2 == 0:
            node = rand_hash(node, a, seed, b)
        else:
            node = rand_hash(a, node, seed, b)
    return node


def h_msg(r, root, idx, m):
    return sha(to_byte(2) + r + root + to_byte(idx) + m)


def prf_msg(sk_prf, idx):
    return sha(to_byte(3) + sk_prf + to_byte(idx))


def keygen(kind, oid, sk_seed, sk_prf, pk_seed):
    h, d = params(kind, oid)
    root = tree_hash(sk_seed, pk_seed, d - 1, 0, h // d)
    return u32(oid) + root + pk_seed, root


def sign(kind, oid, sk_seed, sk_prf, pk_seed, root, idx, m):
    h, d = params(kind, oid)
    th = h // d
    ib = idx_bytes(h, d)
    r = prf_msg(sk_prf, idx)
    mp = h_msg(r, root, idx, m)
    itree = idx >> th
    ileaf = idx & ((1 << th) - 1)
    out = idx.to_bytes(ib, 'big') + r
    node = None
    for j in range(d):
        if j > 0:
            node = tree_hash(sk_seed, pk_seed, j - 1, itree, th)
            ileaf = itree & ((1 << th) - 1)
            itree >>= th
        out += tree_sig(sk_seed, pk_seed, j, itree, ileaf, node if j > 0 else mp, th)
    return out


def verify(kind, oid, pub, m, sig):
    h, d = params(kind, oid)
    th = h // d
    ib = idx_bytes(h, d)
    if len(pub) != 68 or int.from_bytes(pub[:4], 'big') != oid:
        return False
    if len(sig) != ib + N + d * (LEN + th) * N:
        return False
    root = pub[4:36]
    seed = pub[36:68]
    idx = int.from_bytes(sig[:ib], 'big')
    if idx >= (1 << h):
        return False
    r = sig[ib:ib + N]
    node = h_msg(r, root, idx, m)
    itree = idx >> th
    ileaf = idx & ((1 << th) - 1)
    o = ib + N
    part = (LEN + th) * N
    for j in range(d):
        node = root_from_sig(sig[o:o + part], seed, j, itree, ileaf, node, th)
        o += part
        ileaf = itree & ((1 << th) - 1)
        itree >>= th
    return node == root
