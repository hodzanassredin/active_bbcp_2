#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/MLKEMData.cp из векторов NIST ACVP-Server (ML-KEM-keyGen-FIPS203 и
ML-KEM-encapDecap-FIPS203, internalProjection.json): python3 make-mlkem.py <каталог с json> > MLKEMData.cp.
Берутся: KeyGen (1 вектор на набор), Encaps (1), Decaps (первый обычный и первый с испорченным шифртекстом),
проверки ключей (первый годный и первый негодный, открытого и секретного)."""
import json, sys, os
d = sys.argv[1]
kg = json.load(open(os.path.join(d, 'ML-KEM-keyGen-FIPS203-internalProjection.json')))
ed = json.load(open(os.path.join(d, 'ML-KEM-encapDecap-FIPS203-internalProjection.json')))
out = []
def const(name, hexs):
    parts = [hexs[i:i + 56] for i in range(0, len(hexs), 56)] or ['']
    out.append('\t\t%s* = ' % name + ' +\n\t\t'.join('"%s"' % p for p in parts) + ';')
for g in kg['testGroups']:
    p = g['parameterSet'].split('-')[-1]; t = g['tests'][0]
    for k in ('d', 'z', 'ek', 'dk'): const('KG%s_%s' % (p, k), t[k])
for g in ed['testGroups']:
    p = g['parameterSet'].split('-')[-1]; f = g['function']
    if f == 'encapsulation':
        t = g['tests'][0]
        for k in ('ek', 'm', 'c', 'k'): const('EN%s_%s' % (p, k), t[k])
    elif f == 'decapsulation':
        ok = [t for t in g['tests'] if t['testPassed']][0]
        bad = [t for t in g['tests'] if not t['testPassed']][0]
        for tag, t in (('OK', ok), ('BAD', bad)):
            for k in ('dk', 'c', 'k'): const('DC%s%s_%s' % (p, tag, k), t[k])
    elif f == 'encapsulationKeyCheck':
        ok = [t for t in g['tests'] if t['testPassed']][0]
        bad = [t for t in g['tests'] if not t['testPassed']][0]
        const('EC%sOK_ek' % p, ok['ek']); const('EC%sBAD_ek' % p, bad['ek'])
    elif f == 'decapsulationKeyCheck':
        ok = [t for t in g['tests'] if t['testPassed']][0]
        bad = [t for t in g['tests'] if not t['testPassed']][0]
        const('DK%sOK_dk' % p, ok['dk']); const('DK%sBAD_dk' % p, bad['dk'])
print('MODULE Crypto_devMLKEMData;')
print('(** Векторы NIST ACVP (ML-KEM, FIPS 203): KeyGen, Encaps, Decaps, проверки ключей.\n\n\tСгенерировано Crypto_dev/Vectors/make-mlkem.py из usnistgov/ACVP-Server, gen-val/json-files. *)\n')
print('\tCONST')
print('\n'.join(out))
print('END Crypto_devMLKEMData.')
