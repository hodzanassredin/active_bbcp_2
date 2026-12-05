#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/O35Data.cp: векторы, собранные OpenSSL 3.5 (ML-DSA, SLH-DSA): самоподписанные сертификаты
SLH-DSA-SHA2-128s и ML-DSA-65, их закрытые ключи в PKCS#8 открытым текстом и под паролем (PBES2, AES-256-CBC,
PBKDF2-HMAC-SHA256 и SHA384), корень и лист SLH-DSA от tools/vtls-certs.sh --slhdsa.
Использование: OPENSSL=~/.local/bin/openssl35 python3 make-o35.py > Crypto_dev/Mod/O35Data.cp"""
import os, subprocess, tempfile, base64, re
O = os.environ.get('OPENSSL', 'openssl')
d = tempfile.mkdtemp()
def run(*a, **k):
    return subprocess.run([O] + list(a), check=True, cwd=d, capture_output=True, **k).stdout
def der(pem):
    b = re.search(rb'-----BEGIN [A-Z ]+-----(.*?)-----END', pem, re.S).group(1)
    return base64.b64decode(b)
out = {}
for tag, alg in (('Slh', 'SLH-DSA-SHA2-128s'), ('Mld', 'ML-DSA-65')):
    run('genpkey', '-algorithm', alg, '-out', tag + '.key')
    run('req', '-x509', '-new', '-key', tag + '.key', '-subj', '/CN=o35-' + tag, '-days', '3650', '-out', tag + '.crt')
    out[tag + 'Cert'] = der(open(d + '/' + tag + '.crt', 'rb').read())
    out[tag + 'Key'] = der(run('pkcs8', '-topk8', '-nocrypt', '-in', tag + '.key', '-outform', 'PEM'))
for tag, prf in (('Slh', 'hmacWithSHA256'), ('Mld', 'hmacWithSHA384')):
    out[tag + 'Enc'] = der(run('pkcs8', '-topk8', '-in', tag + '.key', '-v2', 'aes-256-cbc', '-v2prf', prf,
                               '-iter', '3000', '-passout', 'pass:o35-пароль'))
# корень и лист, выданные tools/vtls-certs.sh --slhdsa (тот же OPENSSL)
vd = os.path.join(d, 'vc')
subprocess.run(['sh', os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools/vtls-certs.sh'), '--slhdsa', vd, 'n1'],
               check=True, capture_output=True, env=dict(os.environ, OPENSSL=O))
out['VtlsCa'] = der(open(vd + '/ca.pem', 'rb').read()); out['VtlsLeaf'] = der(open(vd + '/n1.pem', 'rb').read())
def cp(name, data):
    h = data.hex().upper(); parts = [h[i:i + 56] for i in range(0, len(h), 56)]
    return '\t\t%s* = ' % name + ' +\n\t\t'.join('"%s"' % p for p in parts) + ';'
print('MODULE Crypto_devO35Data;')
print('(** Векторы OpenSSL 3.5 для Crypto_devO35, DER в hex: сертификаты SLH-DSA-SHA2-128s и ML-DSA-65, их закрытые ключи')
print('\tPKCS#8 и те же ключи под паролем «o35-пароль» (UTF-8, PBES2, AES-256-CBC, 3000 итераций; SLH — HMAC-SHA-256, ML-DSA —')
print('\tHMAC-SHA-384). Сгенерировано make-o35.py. *)\n')
print('\tCONST')
for k in ('SlhCert', 'SlhKey', 'SlhEnc', 'MldCert', 'MldKey', 'MldEnc', 'VtlsCa', 'VtlsLeaf'):
    print(cp(k, out[k]))
print('END Crypto_devO35Data.')
