#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/TlsMlDsaData.cp: самоподписанные сертификаты ML-DSA-44/65/87 (openssl 3.5) и закрытые ключи
PKCS#8 (44 — seed, 65 — расширенный, 87 — оба вида и те же ключи в формах seed и расширенный).
  openssl req -x509 -newkey ml-dsa-87 -nodes -keyout k87.key -out c87.pem -days 36500 -config s.cnf   (CN=localhost, SAN localhost)
  openssl pkey -in k87.key -provparam ml-dsa.output_formats=seed-only|priv-only|seed-priv -out k87s|k87p|k87b.key
python3 make-tlsmldsa-data.py <каталог> > TlsMlDsaData.cp. Перевод строки в значениях заменён на '|' (в base64 его нет)."""
import sys, os
d = sys.argv[1]
files = [('C44', 'c44.pem'), ('K44', 'k44.key'), ('C65', 'c65.pem'), ('K65', 'k65.key'), ('C87', 'c87.pem'), ('K87B', 'k87b.key'),
         ('K87S', 'k87s.key'), ('K87P', 'k87p.key')]
out = ['MODULE Crypto_devTlsMlDsaData;', '(** Сертификаты и закрытые ключи ML-DSA для проверки TLS 1.3 (make-tlsmldsa-data.py); перевод строки — «|». *)', '', '\tCONST']
for name, f in files:
    t = open(os.path.join(d, f)).read().strip().replace('\n', '|')
    parts = [t[i:i + 56] for i in range(0, len(t), 56)]
    out.append('\t\t%s* = ' % name + ' +\n\t\t'.join('"%s"' % p for p in parts) + ';')
out.append('END Crypto_devTlsMlDsaData.')
print('\n'.join(out))
