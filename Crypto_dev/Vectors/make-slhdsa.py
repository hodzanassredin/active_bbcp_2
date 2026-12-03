#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/SLHDSAData.cp из векторов NIST ACVP-Server (SLH-DSA-keyGen-FIPS205, SLH-DSA-sigGen-FIPS205,
SLH-DSA-sigVer-FIPS205, internalProjection.json): python3 make-slhdsa.py <каталог с json> > SLHDSAData.cp.
Номер набора: 0 SHA2-128s, 1 SHAKE-128s, 2 SHA2-128f, 3 SHAKE-128f, 4 SHA2-192s, 5 SHAKE-192s, 6 SHA2-192f, 7 SHAKE-192f,
8 SHA2-256s, 9 SHAKE-256s, 10 SHA2-256f, 11 SHAKE-256f.
Берутся: KeyGen (1 вектор на набор); чистая детерминированная подпись на набор (по ней же проверка годной подписи);
HashSLH-DSA (OID и дайджест считаются здесь), внутренняя и с additionalRandomness — для наборов 128f и 192f/256f по списку;
негодные подписи из sigVer для наборов 0 и 3."""
import json, sys, os, hashlib
d = sys.argv[1]
def load(n): return json.load(open(os.path.join(d, 'SLH-DSA-%s-FIPS205-internalProjection.json' % n)))
def idx(name):
    p = name.split('-')  # SLH, DSA, SHA2|SHAKE, 128s
    size = {'128': 0, '192': 1, '256': 2}[p[3][:3]]
    return (size * 2 + (1 if p[3].endswith('f') else 0)) * 2 + (1 if p[2] == 'SHAKE' else 0)
OIDS = {'SHA2-256': '0609608648016503040201', 'SHA2-384': '0609608648016503040202', 'SHA2-512': '0609608648016503040203',
        'SHA2-224': '0609608648016503040204', 'SHA2-512/224': '0609608648016503040205', 'SHA2-512/256': '0609608648016503040206',
        'SHA3-224': '0609608648016503040207', 'SHA3-256': '0609608648016503040208', 'SHA3-384': '0609608648016503040209',
        'SHA3-512': '060960864801650304020A', 'SHAKE-128': '060960864801650304020B', 'SHAKE-256': '060960864801650304020C'}
HN = {'SHA2-256': 'sha256', 'SHA2-384': 'sha384', 'SHA2-512': 'sha512', 'SHA2-224': 'sha224', 'SHA2-512/224': 'sha512_224',
      'SHA2-512/256': 'sha512_256', 'SHA3-224': 'sha3_224', 'SHA3-256': 'sha3_256', 'SHA3-384': 'sha3_384', 'SHA3-512': 'sha3_512'}
def ph(alg, m):
    if alg in HN: return hashlib.new(HN[alg], m).digest()
    if alg == 'SHAKE-128': return hashlib.shake_128(m).digest(32)
    return hashlib.shake_256(m).digest(64)
out = []
def const(name, hexs):
    parts = [hexs[i:i + 56] for i in range(0, len(hexs), 56)] or ['']
    out.append('\t\t%s* = ' % name + ' +\n\t\t'.join('"%s"' % p for p in parts) + ';')
for g in load('keyGen')['testGroups']:
    t = g['tests'][0]
    for k in ('skSeed', 'skPrf', 'pkSeed', 'pk', 'sk'): const('KG%d_%s' % (idx(g['parameterSet']), k), t[k])
sg = load('sigGen')
def first(**kw):
    for g in sg['testGroups']:
        if idx(g['parameterSet']) == kw['x'] and all(g.get(k) == v for k, v in kw.items() if k != 'x'): return g
for x in range(12):
    g = first(x=x, deterministic=True, signatureInterface='external', preHash='pure'); t = g['tests'][0]
    for k in ('sk', 'pk', 'context', 'message', 'signature'): const('SG%dP_%s' % (x, k), t[k])
for x in (2, 3, 11):
    g = first(x=x, deterministic=True, signatureInterface='external', preHash='preHash')
    t = [t for t in g['tests'] if t['hashAlg'] in HN or t['hashAlg'] in ('SHAKE-128', 'SHAKE-256')][0]
    const('SG%dH_sk' % x, t['sk']); const('SG%dH_context' % x, t['context'])
    const('SG%dH_oid' % x, OIDS[t['hashAlg']]); const('SG%dH_ph' % x, ph(t['hashAlg'], bytes.fromhex(t['message'])).hex().upper())
    const('SG%dH_signature' % x, t['signature'])
for x in (2, 3):
    g = first(x=x, deterministic=True, signatureInterface='internal'); t = g['tests'][0]
    for k in ('sk', 'message', 'signature'): const('SG%dI_%s' % (x, k), t[k])
for x in (2, 3, 6):
    g = first(x=x, deterministic=False, signatureInterface='external', preHash='pure'); t = g['tests'][0]
    for k in ('sk', 'context', 'message', 'additionalRandomness', 'signature'): const('SG%dR_%s' % (x, k), t[k])
sv = load('sigVer')
for x in (0, 3):
    g = [g for g in sv['testGroups'] if idx(g['parameterSet']) == x and g['signatureInterface'] == 'external' and g['preHash'] == 'pure'][0]
    seen = set()
    for t in g['tests']:
        r = t['reason']
        key = ('R' if 'signature - R' in r else 'F' if 'SIGFORS' in r else 'H' if 'SIGHT' in r else 'M' if 'message' in r and 'modified' in r else None)
        if key is None or key in seen or t['testPassed'] in (True, 'True'): continue
        seen.add(key)
        for k in ('pk', 'message', 'context', 'signature'): const('SV%d%s_%s' % (x, key, k), t[k])
print('MODULE Crypto_devSLHDSAData;')
print('(** Векторы NIST ACVP (SLH-DSA, FIPS 205): KeyGen, подпись (чистая, HashSLH-DSA, внутренняя, с additionalRandomness), '
      'негодные подписи.\n\n\tСгенерировано Crypto_dev/Vectors/make-slhdsa.py из usnistgov/ACVP-Server, gen-val/json-files. *)\n')
print('\tCONST')
print('\n'.join(out))
print('END Crypto_devSLHDSAData.')
