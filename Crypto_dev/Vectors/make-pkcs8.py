#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/PKCS8Data.cp: векторы PKCS#8 под паролем (PBES2, ADR 0109).
Использование: python3 make-pkcs8.py > Crypto_dev/Mod/PKCS8Data.cp   (нужны openssl и python cryptography)
Независимые источники: PBKDF2 — hashlib; PBES2 с AES-256-CBC и AES-256-GCM — собственная сборка DER на Python
(hashlib.pbkdf2_hmac, cryptography); EncryptedPrivateKeyInfo ключа EC P-256 — openssl pkcs8 -topk8 -v2 (openssl 3.0).
ML-DSA-ключи упаковывает Python (у openssl здесь нет ML-DSA): seed-форма PKCS#8 из draft-ietf-lamps-dilithium-certificates."""
import hashlib, os, subprocess, tempfile, base64
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

def tlv(tag, body):
    n = len(body)
    if n < 128: l = bytes([n])
    elif n < 256: l = bytes([0x81, n])
    else: l = bytes([0x82, n >> 8, n & 255])
    return bytes([tag]) + l + body
def oid(h): return tlv(6, bytes.fromhex(h))
def integer(v):
    b = v.to_bytes((v.bit_length() + 7) // 8 or 1, 'big')
    if b[0] & 0x80: b = b'\0' + b
    return tlv(2, b)
HMACOID = {'sha256': '2A864886F70D0209', 'sha384': '2A864886F70D020A', 'sha512': '2A864886F70D020B'}

def pbes2(plain, pw, prf, scheme, iters, salt, iv):
    key = hashlib.pbkdf2_hmac(prf, pw, salt, iters, 32)
    if scheme == 'cbc':
        pad = 16 - len(plain) % 16
        c = Cipher(algorithms.AES(key), modes.CBC(iv)).encryptor()
        data = c.update(plain + bytes([pad]) * pad) + c.finalize()
        enc = tlv(0x30, oid('60864801650304012A') + tlv(4, iv))
    else:
        data = AESGCM(key).encrypt(iv, plain, b'')   # шифртекст || тег (16)
        enc = tlv(0x30, oid('60864801650304012E') + tlv(0x30, tlv(4, iv) + integer(16)))
    kdf = tlv(0x30, oid('2A864886F70D01050C') + tlv(0x30, tlv(4, salt) + integer(iters)
              + tlv(0x30, oid(HMACOID[prf]) + b'\x05\x00')))
    alg = tlv(0x30, oid('2A864886F70D01050D') + tlv(0x30, kdf + enc))
    return tlv(0x30, alg + tlv(4, data))

def cpstr(name, data, doc):
    h = data.hex().upper()
    parts = [h[i:i + 56] for i in range(0, len(h), 56)] or ['']
    return '\t\t%s* = ' % name + ' +\n\t\t'.join('"%s"' % p for p in parts) + ';\t(* %s *)' % doc

def openssl(*a, inp=None):
    return subprocess.run(['openssl'] + list(a), input=inp, capture_output=True, check=True).stdout

out = []
def add(name, data, doc): out.append(cpstr(name, data, doc))

# --- PBKDF2 (hashlib) ---
for nm, prf, pw, salt, it, dk in (('Kdf256a', 'sha256', b'passwd', b'salt', 1, 64), ('Kdf256b', 'sha256', b'Password', b'NaCl', 80000, 64),
                                  ('Kdf384', 'sha384', b'password', b'saltSALTsaltSALTsaltSALTsaltSALTsalt', 4096, 72),
                                  ('Kdf512', 'sha512', b'password', b'salt', 2, 40)):
    add(nm, hashlib.pbkdf2_hmac(prf, pw, salt, it, dk), 'PBKDF2-HMAC-%s, %s, %s, c=%d, dkLen=%d' % (prf, pw.decode(), salt.decode(), it, dk))

# --- ключ EC P-256 и openssl ---
with tempfile.TemporaryDirectory() as d:
    key = openssl('ecparam', '-name', 'prime256v1', '-genkey', '-noout')
    plain = openssl('pkcs8', '-topk8', '-nocrypt', '-outform', 'DER', inp=key)
    add('EcPlain', plain, 'PKCS#8 ключ EC P-256 (openssl pkcs8 -nocrypt)')
    for nm, prf in (('EcOsslSha256', 'hmacWithSHA256'), ('EcOsslSha384', 'hmacWithSHA384'), ('EcOsslSha512', 'hmacWithSHA512')):
        enc = openssl('pkcs8', '-topk8', '-v2', 'aes-256-cbc', '-v2prf', prf, '-iter', '2048', '-passout', 'pass:s3cret-pw', '-outform', 'DER', inp=key)
        add(nm, enc, 'EncryptedPrivateKeyInfo от openssl: PBES2, %s, AES-256-CBC, 2048 итераций, пароль s3cret-pw' % prf)

# --- ML-DSA-44 seed-форма, собранная Python ---
seed = bytes((i * 11 + 5) % 256 for i in range(32))
mlplain = tlv(0x30, integer(0) + tlv(0x30, oid('608648016503040311')) + tlv(4, b'\x80\x20' + seed))
add('MlSeed', seed, 'seed ML-DSA-44')
add('MlPlain', mlplain, 'PKCS#8 ML-DSA-44, форма seed [0]')
salt = bytes((i * 3 + 1) % 256 for i in range(16)); iv16 = bytes((i * 5 + 2) % 256 for i in range(16)); iv12 = iv16[:12]
add('MlCbc256', pbes2(mlplain, b'pw-\xd0\xbf\xd0\xb0\xd1\x80\xd0\xbe\xd0\xbb\xd1\x8c', 'sha256', 'cbc', 1000, salt, iv16), 'PBES2 SHA-256 + AES-256-CBC, 1000 итераций, пароль pw-пароль (UTF-8)')
add('MlGcm384', pbes2(mlplain, b'gcm-pw', 'sha384', 'gcm', 1500, salt, iv12), 'PBES2 SHA-384 + AES-256-GCM, 1500 итераций, пароль gcm-pw')
add('MlCbc512', pbes2(mlplain, b'', 'sha512', 'cbc', 3, salt, iv16), 'PBES2 SHA-512 + AES-256-CBC, 3 итерации, пустой пароль')
add('Salt', salt, 'соль для EncryptDet'); add('Iv16', iv16, 'IV CBC для EncryptDet'); add('Iv12', iv12, 'nonce GCM для EncryptDet')

print('MODULE Crypto_devPKCS8Data;')
print('(** Векторы PKCS#8 под паролем для Crypto_devPKCS8 (hex). Сгенерировано make-pkcs8.py: PBKDF2 и PBES2 — hashlib и')
print('\tcryptography (Python), EncryptedPrivateKeyInfo ключа EC — openssl 3.0.13; openssl с ML-DSA в среде не было. *)\n')
print('\tCONST')
print('\n'.join(out))
print('END Crypto_devPKCS8Data.')
