#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/XMSSData.cp — векторы XMSS/XMSS^MT (SHA2-256, n = 32):

  * B0..B5 — Botan src/tests/data/pubkey/xmss_sig.vec (SHA2_10_256), сгенерированы эталонной реализацией
    авторов XMSS; закрытый ключ Botan: OID(4) корень(32) PK_SEED(32) индекс(4) SK_PRF(32) SK_SEED(32)
    [метод вывода WOTS+(1)]. Векторы 0, 2, 4 используют вывод WOTS+ по NIST SP 800-208 (метод 2),
    векторы 1, 3, 5 — устаревший вывод Botan 2.x (только проверка).
  * C1, C2 — сертификаты RFC 9802, приложения B (XMSS_SHA2_10_256) и C (XMSSMT_SHA2_20/2_256):
    открытый ключ, подписываемые байты TBS и подпись.
  * K1..K4 — подписи, посчитанные xmssref.py на фиксированных зёрнах: XMSS^MT 20/4 (idx 0 и 1000),
    40/8 (idx 2^33 + 5) и 60/12 (idx 2^59 + 12345).

Запуск: python3 make-xmss.py > ../Mod/XMSSData.cp"""
import hashlib
import re
import sys

sys.path.insert(0, '.')
import xmssref as X


def const(name, data):
    h = data.hex().upper()
    parts = [h[i:i + 56] for i in range(0, len(h), 56)] or ['']
    return '\t\t%s* = %s;' % (name, ' +\n\t\t'.join('"%s"' % p for p in parts))


def tlv(b, ofs):
    tag = b[ofs]
    ofs += 1
    n = b[ofs]
    ofs += 1
    if n & 0x80:
        k = n & 0x7F
        n = int.from_bytes(b[ofs:ofs + k], 'big')
        ofs += k
    return tag, ofs, n


def cert_parts(path):
    b = open(path, 'rb').read()
    tag, o, n = tlv(b, 0)                       # Certificate ::= SEQUENCE { tbs, algid, signature }
    _, io, il = tlv(b, o)                       # tbsCertificate — целиком, с тегом и длиной
    tbs = b[o:io + il]
    ofs = o
    items = []
    while ofs < o + n:
        t, io, il = tlv(b, ofs)
        items.append((t, io, il))
        ofs = io + il
    sig = b[items[2][1] + 1: items[2][1] + items[2][2]]     # BIT STRING без байта неиспользованных бит

    def walk(off, end, acc):
        while off < end:
            t, io, il = tlv(b, off)
            acc.append((t, io, il))
            if t & 0x20:
                walk(io, io + il, acc)
            off = io + il
        return acc

    pubs = [b[i[1] + 1: i[1] + i[2]] for i in walk(o, o + n, []) if i[0] == 0x03]
    pub = [p for p in pubs if len(p) == 68][0]
    return pub, tbs, sig


def botan_vectors(path):
    lines = open(path).read().split('\n')
    vecs, cur = [], {}
    for ln in lines:
        m = re.match(r'^(Params|Msg|PrivateKey|Signature) = ?(.*)$', ln)
        if m:
            if m.group(1) == 'Params' and cur:
                vecs.append(cur)
                cur = {}
            cur[m.group(1)] = m.group(2).strip()
    if cur:
        vecs.append(cur)
    return [d for d in vecs if d.get('Params') == 'SHA2_10_256']


out = []
out.append('MODULE Crypto_devXMSSData;')
out.append('(** Векторы XMSS/XMSS^MT (RFC 8391, SHA2-256, n = 32): Botan xmss_sig.vec (SHA2_10_256), сертификаты\n'
           '\tRFC 9802 (приложения B и C) и подписи, посчитанные независимой реализацией xmssref.py.\n\n'
           '\tСгенерировано Crypto_dev/Vectors/make-xmss.py. *)\n')
out.append('\tCONST')

for i, d in enumerate(botan_vectors('xmss-botan.vec')):
    sk = bytes.fromhex(d['PrivateKey'])
    root, pkseed, prf, seed = sk[4:36], sk[36:68], sk[72:104], sk[104:136]
    out.append(const('B%d_pub' % i, sk[:4] + root + pkseed))
    out.append(const('B%d_root' % i, root))
    out.append(const('B%d_prf' % i, prf))
    out.append(const('B%d_seed' % i, seed))
    out.append(const('B%d_msg' % i, bytes.fromhex(d.get('Msg', ''))))
    out.append(const('B%d_sig' % i, bytes.fromhex(d['Signature'])))

for name, path in (('C1', 'xmss-rfc9802-cert1.der'), ('C2', 'xmss-rfc9802-cert2.der')):
    pub, tbs, sig = cert_parts(path)
    out.append(const('%s_pub' % name, pub))
    out.append(const('%s_tbs' % name, tbs))
    out.append(const('%s_sig' % name, sig))

KATS = [
    ('K1', 'xmssmt', 2, 0, b'xmss-mt 20/4 first signature'),
    ('K2', 'xmssmt', 2, 1000, bytes(range(32))),
    ('K3', 'xmssmt', 5, (1 << 33) + 5, b'xmss-mt 40/8 high tree index'),
    ('K4', 'xmssmt', 8, (1 << 59) + 12345, b'xmss-mt 60/12 deepest set'),
]
for name, kind, oid, idx, msg in KATS:
    seed = hashlib.sha256(('sk-seed ' + name).encode()).digest()
    prf = hashlib.sha256(('sk-prf ' + name).encode()).digest()
    pk = hashlib.sha256(('pk-seed ' + name).encode()).digest()
    pub, root = X.keygen(kind, oid, seed, prf, pk)
    sig = X.sign(kind, oid, seed, prf, pk, root, idx, msg)
    assert X.verify(kind, oid, pub, msg, sig)
    out.append(const('%s_seed' % name, seed))
    out.append(const('%s_prf' % name, prf))
    out.append(const('%s_pk' % name, pk))
    out.append(const('%s_idx' % name, idx.to_bytes(8, 'big')))
    out.append(const('%s_msg' % name, msg))
    out.append(const('%s_pub' % name, pub))
    out.append(const('%s_sig' % name, sig))

out.append('END Crypto_devXMSSData.')
print('\n'.join(out))
