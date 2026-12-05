#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/X509SlhData.cp из текста RFC 9909 (приложение C): пример открытого ключа, закрытого ключа
PKCS#8 и самоподписанного сертификата id-slh-dsa-sha2-128s — независимые векторы для разбора и проверки подписи.
Использование: curl -sL https://www.rfc-editor.org/rfc/rfc9909.txt -o rfc9909.txt
               python3 make-x509slh.py rfc9909.txt > Crypto_dev/Mod/X509SlhData.cp"""
import sys, re, base64
t = open(sys.argv[1], encoding='utf-8').read()
def block(kind):
    m = re.search(r'-----BEGIN %s-----(.*?)-----END %s-----' % (kind, kind), t, re.S)
    lines = [l.strip() for l in m.group(1).splitlines()]
    b64 = ''.join(l for l in lines if re.fullmatch(r'[A-Za-z0-9+/=]+', l))
    return base64.b64decode(b64)
def cp(name, data, doc):
    h = data.hex().upper(); parts = [h[i:i + 56] for i in range(0, len(h), 56)]
    return '\t\t%s* = ' % name + ' +\n\t\t'.join('"%s"' % p for p in parts) + ';\t(* %s *)' % doc
spki = block('PUBLIC KEY'); sk = block('PRIVATE KEY'); cert = block('CERTIFICATE')
assert spki[-32:] == sk[-32:] and len(sk) == 84 and len(spki) == 50
print('MODULE Crypto_devX509SlhData;')
print('(** Примеры RFC 9909 (приложение C) для Crypto_devX509Slh, DER в hex: открытый ключ (C.1, SubjectPublicKeyInfo), закрытый')
print('\tключ PKCS#8 (C.2) и самоподписанный сертификат (C.3), все id-slh-dsa-sha2-128s. Сгенерировано make-x509slh.py. *)\n')
print('\tCONST')
print(cp('RfcSpki', spki, 'RFC 9909, C.1'))
print(cp('RfcKey', sk, 'RFC 9909, C.2'))
print(cp('RfcCert', cert, 'RFC 9909, C.3'))
print('END Crypto_devX509SlhData.')
