#!/usr/bin/env python3
"""Фикстуры степлинга OCSP для центров цепочки (пункт 30, ADR 0192) для Crypto_devOcspAia: пишет
Crypto_dev/Mod/OcspChainData.cp. Нужны openssl 3.x (OPENSSL=~/.local/bin/openssl35) и python cryptography. Ключи тестовые.
Запуск: python3 make-ocsp-chain-data.py > ../../Mod/OcspChainData.cp"""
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
for n in ("root", "inter", "leaf"):
    sh("ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", n + ".key")
sh("req", "-x509", "-new", "-key", "root.key", "-subj", "/CN=Ocsp Chain Root", "-days", "36500", "-out", "root.pem",
   "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign")
sh("req", "-new", "-key", "inter.key", "-subj", "/CN=Ocsp Chain Inter", "-out", "inter.csr")
w("i.cnf", "basicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\n"
  "authorityInfoAccess=OCSP;URI:http://127.0.0.1:8889/ocsp\n")
sh("x509", "-req", "-in", "inter.csr", "-CA", "root.pem", "-CAkey", "root.key", "-set_serial", "16385",
   "-days", "36500", "-extfile", "i.cnf", "-out", "inter.pem")
sh("req", "-new", "-key", "leaf.key", "-subj", "/CN=localhost", "-out", "leaf.csr")
w("e.cnf", "subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\nauthorityInfoAccess=OCSP;URI:http://127.0.0.1:8888/ocsp\n")
sh("x509", "-req", "-in", "leaf.csr", "-CA", "inter.pem", "-CAkey", "inter.key", "-set_serial", "16386",
   "-days", "36500", "-extfile", "e.cnf", "-out", "leaf.pem")
sh("pkcs8", "-topk8", "-nocrypt", "-in", "leaf.key", "-out", "leaf8.key")
root = cx.load_pem_x509_certificate(r("root.pem")); inter = cx.load_pem_x509_certificate(r("inter.pem"))
leaf = cx.load_pem_x509_certificate(r("leaf.pem"))
rootkey = serialization.load_pem_private_key(r("root.key"), None)
interkey = serialization.load_pem_private_key(r("inter.key"), None)
D = datetime.datetime
def resp(cert, issuer, key, status):
    rev = D(2026, 1, 1) if status == co.OCSPCertStatus.REVOKED else None
    b = co.OCSPResponseBuilder().add_response(cert, issuer, hashes.SHA1(), status, D(2026, 1, 1), D(2126, 1, 1), rev, None)
    b = b.responder_id(co.OCSPResponderEncoding.NAME, issuer)
    return b.sign(key, hashes.SHA256()).public_bytes(serialization.Encoding.DER)
G, R = co.OCSPCertStatus.GOOD, co.OCSPCertStatus.REVOKED
interGood = resp(inter, root, rootkey, G)
bad = bytearray(interGood); bad[-5] ^= 0x01
def const(name, data):
    parts = textwrap.wrap(base64.b64encode(data).decode(), 110)
    return "\t\t%s* = %s;\n" % (name, " +\n\t\t".join('"%s"' % p for p in parts))
def pem(name, *ns):
    parts = textwrap.wrap("".join("".join(r(n, "r").split("\n")) for n in ns), 110)
    return "\t\t%s* = %s;\n" % (name, " +\n\t\t".join('"%s"' % p for p in parts))
out = ["MODULE Crypto_devOcspChainData;\n(** Фикстуры степлинга OCSP для центров цепочки (пункт 30 очереди). Сгенерированы\n"
       "\tCrypto_dev/Vectors/ocsp/make-ocsp-chain-data.py (openssl 3.x и python cryptography). Root — корень; Inter (0x4001) —\n"
       "\tпромежуточный центр с AIA (OCSP http://127.0.0.1:8889/ocsp); Leaf (0x4002) — лист от Inter с AIA\n"
       "\t(http://127.0.0.1:8888/ocsp); Chain — Leaf и Inter одним текстом; ключ листа — PKCS#8. LeafGood — good о Leaf от Inter;\n"
       "\tInterGood, InterRevoked — о Inter от Root; InterBadSig — InterGood с испорченной подписью. Ответы — DER в base64. *)\n\n\tCONST\n"]
out.append(pem("RootPem", "root.pem")); out.append(pem("InterPem", "inter.pem")); out.append(pem("LeafPem", "leaf.pem"))
out.append(pem("ChainPem", "leaf.pem", "inter.pem")); out.append(pem("LeafKeyPem", "leaf8.key"))
out.append(const("LeafGood", resp(leaf, inter, interkey, G))); out.append(const("InterGood", interGood))
out.append(const("InterRevoked", resp(inter, root, rootkey, R))); out.append(const("InterBadSig", bytes(bad)))
out.append("\nEND Crypto_devOcspChainData.\n")
sys.stdout.write("\n".join(out))
