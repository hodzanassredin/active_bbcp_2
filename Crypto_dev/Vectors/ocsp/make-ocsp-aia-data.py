#!/usr/bin/env python3
"""Фикстуры OCSP по AIA, nonce и must-staple (ADR 0146) для Crypto_devOcspAia: пишет Crypto_dev/Mod/OcspAiaData.cp.
Нужны openssl 3.x (OPENSSL=~/.local/bin/openssl35) и python cryptography. Ключи тестовые.
Запуск: python3 make-ocsp-aia-data.py > ../../Mod/OcspAiaData.cp"""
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
for n in ("ca", "staple", "plain"):
    sh("ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", n + ".key")
sh("req", "-x509", "-new", "-key", "ca.key", "-subj", "/CN=Ocsp Aia CA", "-days", "36500", "-out", "ca.pem",
   "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign")
def issue(n, extra, serial):
    sh("req", "-new", "-key", n + ".key", "-subj", "/CN=localhost", "-out", n + ".csr")
    w("e.cnf", "subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\n" + extra)
    sh("x509", "-req", "-in", n + ".csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-set_serial", serial,
       "-days", "36500", "-extfile", "e.cnf", "-out", n + ".pem")
issue("staple", "authorityInfoAccess=OCSP;URI:http://127.0.0.1:8888/ocsp,caIssuers;URI:http://127.0.0.1:8888/ca.der\n"
      "tlsfeature=status_request\n", "8193")
issue("plain", "authorityInfoAccess=caIssuers;URI:http://127.0.0.1:8888/ca.der\n", "8194")
sh("pkcs8", "-topk8", "-nocrypt", "-in", "staple.key", "-out", "staple8.key")
sh("pkcs8", "-topk8", "-nocrypt", "-in", "plain.key", "-out", "plain8.key")
sh("ocsp", "-issuer", "ca.pem", "-cert", "staple.pem", "-no_nonce", "-reqout", "req.der")
cacert = cx.load_pem_x509_certificate(r("ca.pem")); lf = cx.load_pem_x509_certificate(r("staple.pem"))
cakey = serialization.load_pem_private_key(r("ca.key"), None)
D = datetime.datetime
def resp(name, nonce):
    b = co.OCSPResponseBuilder().add_response(lf, cacert, hashes.SHA1(), co.OCSPCertStatus.GOOD, D(2026, 1, 1), D(2126, 1, 1), None, None)
    b = b.responder_id(co.OCSPResponderEncoding.NAME, cacert)
    if nonce is not None: b = b.add_extension(cx.OCSPNonce(nonce), False)
    open(os.path.join(d, name + ".der"), "wb").write(b.sign(cakey, hashes.SHA256()).public_bytes(serialization.Encoding.DER))
resp("nonce", bytes(range(1, 17)))
resp("nononce", None)
def const(name, data):
    parts = textwrap.wrap(base64.b64encode(data).decode(), 110)
    return "\t\t%s* = %s;\n" % (name, " +\n\t\t".join('"%s"' % p for p in parts))
def pem(name, n):
    parts = textwrap.wrap("".join(r(n, "r").split("\n")), 110)
    return "\t\t%s* = %s;\n" % (name, " +\n\t\t".join('"%s"' % p for p in parts))
out = ["MODULE Crypto_devOcspAiaData;\n(** Фикстуры OCSP по AIA, nonce и must-staple (ADR 0146). Сгенерированы Crypto_dev/Vectors/ocsp/make-ocsp-aia-data.py\n"
       "\t(openssl 3.x и python cryptography). Ca — корень; Staple (0x2001) — лист с AIA (OCSP http://127.0.0.1:8888/ocsp) и\n"
       "\ttls_feature status_request; Plain (0x2002) — лист с AIA без OCSP и без must-staple; ключи листов — PKCS#8. Req — запрос openssl о Staple без nonce;\n"
       "\tNonce — good о Staple с nonce 01..10 (16 байт); NoNonce — то же без nonce. Ответы — DER в base64. *)\n\n\tCONST\n"]
out.append(pem("CaPem", "ca.pem")); out.append(pem("StaplePem", "staple.pem")); out.append(pem("PlainPem", "plain.pem"))
out.append(pem("StapleKeyPem", "staple8.key")); out.append(pem("PlainKeyPem", "plain8.key"))
out.append(const("Req", r("req.der"))); out.append(const("Nonce", r("nonce.der"))); out.append(const("NoNonce", r("nononce.der")))
out.append("\nEND Crypto_devOcspAiaData.\n")
sys.stdout.write("\n".join(out))
