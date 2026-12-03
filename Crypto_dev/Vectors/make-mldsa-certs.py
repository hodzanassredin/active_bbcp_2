#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/MLDSACerts.cp: сертификаты ML-DSA (openssl 3.5) в DER, шестнадцатеричными строками.
Использование: python3 make-mldsa-certs.py <каталог с ca65.pem ca87.pem leaf-ec.pem leaf-mldsa.pem> > MLDSACerts.cp
Каталог готовит команда из docs: openssl req -x509 -newkey ML-DSA-65 ...; лист EC P-256 подписан ca65, лист ML-DSA-44 — ca87."""
import sys, os, base64, re
d = sys.argv[1]
def der(name):
    pem = open(os.path.join(d, name)).read()
    b = re.search(r'-----BEGIN CERTIFICATE-----(.*?)-----END CERTIFICATE-----', pem, re.S).group(1)
    return base64.b64decode(b).hex().upper()
out = []
for const, f in (('CA65', 'ca65.pem'), ('CA87', 'ca87.pem'), ('LeafEC', 'leaf-ec.pem'), ('LeafMlDsa', 'leaf-mldsa.pem')):
    h = der(f); parts = [h[i:i + 56] for i in range(0, len(h), 56)]
    out.append('\t\t%s* = ' % const + ' +\n\t\t'.join('"%s"' % p for p in parts) + ';')
print('MODULE Crypto_devMLDSACerts;')
print('(** Сертификаты ML-DSA для Crypto_devMLDSA.TestCertChain (DER, hex): корни ML-DSA-65 (CA65) и ML-DSA-87 (CA87),')
print('\tлист EC P-256 под CA65 (LeafEC), лист ML-DSA-44 под CA87 (LeafMlDsa). Сгенерировано make-mldsa-certs.py, openssl 3.5.4. *)\n')
print('\tCONST')
print('\n'.join(out))
print('END Crypto_devMLDSACerts.')
