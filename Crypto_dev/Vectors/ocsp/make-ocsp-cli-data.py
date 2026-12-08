#!/usr/bin/env python3
"""Фикстуры клиентского запроса OCSP по AIA (пункт 31, ADR 0169) для Crypto_devOcspAia: пишет
Crypto_dev/Mod/OcspCliData.cp. Нужны openssl 3.x (OPENSSL=~/.local/bin/openssl35) и python cryptography. Ключи тестовые.
Запуск: python3 make-ocsp-cli-data.py > ../../Mod/OcspCliData.cp"""
import base64, datetime, os, subprocess, sys, tempfile, textwrap
from cryptography import x509 as cx
from cryptography.x509 import ocsp as co
from cryptography.hazmat.primitives import hashes, serialization
O = os.environ.get("OPENSSL", os.path.expanduser("~/.local/bin/openssl35"))
d = tempfile.mkdtemp()
def sh(*a):
    p = subprocess.run([O] + list(a), cwd=d, capture_output=True)
    if p.returncode: sys.stderr.write(" ".join(a) + "\n" + p.stderr.decode()); sys.exit(1)
def w(n, t): open(os.path.join(d, n), "w").write(t)
def r(n, mode="rb"): return open(os.path.join(d, n), mode).read()
for n in ("ca", "leaf"):
    sh("ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", n + ".key")
sh("req", "-x509", "-new", "-key", "ca.key", "-subj", "/CN=Ocsp Client CA", "-days", "36500", "-out", "ca.pem",
   "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign")
sh("req", "-new", "-key", "leaf.key", "-subj", "/CN=localhost", "-out", "leaf.csr")
w("e.cnf", "subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\nauthorityInfoAccess=OCSP;URI:http://127.0.0.1:8888/ocsp\n")
sh("x509", "-req", "-in", "leaf.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-set_serial", "12289",
   "-days", "36500", "-extfile", "e.cnf", "-out", "leaf.pem")
sh("pkcs8", "-topk8", "-nocrypt", "-in", "leaf.key", "-out", "leaf8.key")
cacert = cx.load_pem_x509_certificate(r("ca.pem")); lf = cx.load_pem_x509_certificate(r("leaf.pem"))
cakey = serialization.load_pem_private_key(r("ca.key"), None)
D = datetime.datetime
def resp(status, nonce):
    rev = (D(2026, 1, 1), None) if status == co.OCSPCertStatus.REVOKED else (None, None)
    b = co.OCSPResponseBuilder().add_response(lf, cacert, hashes.SHA1(), status, D(2026, 1, 1), D(2126, 1, 1), rev[0], rev[1])
    b = b.responder_id(co.OCSPResponderEncoding.NAME, cacert)
    if nonce is not None: b = b.add_extension(cx.OCSPNonce(nonce), False)
    return b.sign(cakey, hashes.SHA256()).public_bytes(serialization.Encoding.DER)
good = resp(co.OCSPCertStatus.GOOD, None)
bad = bytearray(good); bad[-5] ^= 0x01	# последний байт s подписи ECDSA
def const(name, data):
    parts = textwrap.wrap(base64.b64encode(data).decode(), 110)
    return "\t\t%s* = %s;\n" % (name, " +\n\t\t".join('"%s"' % p for p in parts))
def pem(name, n):
    parts = textwrap.wrap("".join(r(n, "r").split("\n")), 110)
    return "\t\t%s* = %s;\n" % (name, " +\n\t\t".join('"%s"' % p for p in parts))
out = ["MODULE Crypto_devOcspCliData;\n(** Фикстуры запроса OCSP клиентом TLS по AIA (ADR 0169). Сгенерированы\n"
       "\tCrypto_dev/Vectors/ocsp/make-ocsp-cli-data.py (openssl 3.x и python cryptography). Ca — корень; Leaf (0x3001) — лист с AIA\n"
       "\t(OCSP http://127.0.0.1:8888/ocsp), без must-staple; ключ — PKCS#8. Good — good без nonce; Revoked — revoked без nonce;\n"
       "\tBadSig — Good с испорченной подписью; WrongNonce — good с nonce 01..10. Ответы — DER в base64. *)\n\n\tCONST\n"]
out.append(pem("CaPem", "ca.pem")); out.append(pem("LeafPem", "leaf.pem")); out.append(pem("LeafKeyPem", "leaf8.key"))
out.append(const("Good", good)); out.append(const("Revoked", resp(co.OCSPCertStatus.REVOKED, None)))
out.append(const("BadSig", bytes(bad))); out.append(const("WrongNonce", resp(co.OCSPCertStatus.GOOD, bytes(range(1, 17)))))
out.append("\nEND Crypto_devOcspCliData.\n")
sys.stdout.write("\n".join(out))
