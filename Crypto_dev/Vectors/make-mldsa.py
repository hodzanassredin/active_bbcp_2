#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/MLDSAData.cp из векторов NIST ACVP-Server (ML-DSA-keyGen-FIPS204, ML-DSA-sigGen-FIPS204,
ML-DSA-sigVer-FIPS204, internalProjection.json): python3 make-mldsa.py <каталог с json> > MLDSAData.cp.
Берутся: KeyGen (1 вектор на набор); подпись на набор — чистая (детерминированная), HashML-DSA (OID и дайджест считаются здесь),
внутренний интерфейс с сообщением M', внутренний с готовым mu, чистая с rnd; проверка на набор — годная и негодная для
внешнего и внутреннего интерфейса."""
import json, sys, os, hashlib
d = sys.argv[1]
def load(n): return json.load(open(os.path.join(d, 'ML-DSA-%s-FIPS204-internalProjection.json' % n)))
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
kg = load('keyGen')
for g in kg['testGroups']:
    p = g['parameterSet'].split('-')[-1]; t = g['tests'][0]
    for k in ('seed', 'pk', 'sk'): const('KG%s_%s' % (p, k), t[k])
sg = load('sigGen')
def first(groups, **kw):
    for g in groups:
        if all(g.get(k) == v for k, v in kw.items()): return g
for ps in ('44', '65', '87'):
    gs = [g for g in sg['testGroups'] if g['parameterSet'].endswith(ps)]
    g = first(gs, deterministic=True, signatureInterface='external', preHash='pure'); t = g['tests'][0]
    for k in ('sk', 'context', 'message', 'signature'): const('SG%sP_%s' % (ps, k), t[k])
    g = first(gs, deterministic=True, signatureInterface='external', preHash='preHash')
    t = [x for x in g['tests'] if x['hashAlg'] in HN or x['hashAlg'] in ('SHAKE-128', 'SHAKE-256')][0]
    const('SG%sH_sk' % ps, t['sk']); const('SG%sH_context' % ps, t['context'])
    const('SG%sH_oid' % ps, OIDS[t['hashAlg']]); const('SG%sH_ph' % ps, ph(t['hashAlg'], bytes.fromhex(t['message'])).hex().upper())
    const('SG%sH_signature' % ps, t['signature'])
    g = first(gs, deterministic=True, signatureInterface='internal', externalMu=False); t = g['tests'][0]
    for k in ('sk', 'message', 'signature'): const('SG%sI_%s' % (ps, k), t[k])
    g = first(gs, deterministic=True, signatureInterface='internal', externalMu=True); t = g['tests'][0]
    for k in ('sk', 'mu', 'signature'): const('SG%sM_%s' % (ps, k), t[k])
    g = first(gs, deterministic=False, signatureInterface='external', preHash='pure'); t = g['tests'][0]
    for k in ('sk', 'context', 'message', 'rnd', 'signature'): const('SG%sR_%s' % (ps, k), t[k])
sv = load('sigVer')
for ps in ('44', '65', '87'):
    for tag, kw in (('P', dict(signatureInterface='external', preHash='pure')), ('I', dict(signatureInterface='internal', externalMu=False))):
        g = first([x for x in sv['testGroups'] if x['parameterSet'].endswith(ps)], **kw)
        ok = [t for t in g['tests'] if t['testPassed'] in (True, 'True')][0]
        bad = [t for t in g['tests'] if t['testPassed'] in (False, 'False')][0]
        for lab, t in (('OK', ok), ('BAD', bad)):
            const('SV%s%s%s_pk' % (ps, tag, lab), t['pk']); const('SV%s%s%s_message' % (ps, tag, lab), t['message'])
            const('SV%s%s%s_signature' % (ps, tag, lab), t['signature'])
            if tag == 'P': const('SV%s%s%s_context' % (ps, tag, lab), t['context'])
print('MODULE Crypto_devMLDSAData;')
print('(** Векторы NIST ACVP (ML-DSA, FIPS 204): KeyGen, подпись (чистая, HashML-DSA, внутренняя, по mu, с rnd), проверка.\n\n\tСгенерировано Crypto_dev/Vectors/make-mldsa.py из usnistgov/ACVP-Server, gen-val/json-files. *)\n')
print('\tCONST')
print('\n'.join(out))
print('END Crypto_devMLDSAData.')
