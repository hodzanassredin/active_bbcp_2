#!/usr/bin/env python3
"""Фикстуры OCSP для Crypto_devOcsp: пишет Crypto_dev/Mod/OcspData.cp.
Нужен openssl 3.x (OPENSSL=~/.local/bin/openssl35). Ключ листа остаётся в данных: он тестовый.
Запуск: python3 make-ocsp-data.py > ../../Mod/OcspData.cp"""
import base64, os, subprocess, sys, tempfile, textwrap
O = os.environ.get("OPENSSL", os.path.expanduser("~/.local/bin/openssl35"))
d = tempfile.mkdtemp()
def sh(*a, **k):
    p = subprocess.run([O] + list(a), cwd=d, capture_output=True, **k)
    if p.returncode: sys.stderr.write(" ".join(a) + "\n" + p.stderr.decode()); sys.exit(1)
def w(n, t): open(os.path.join(d, n), "w").write(t)
def r(n, mode="rb"): return open(os.path.join(d, n), mode).read()
def ec(n): sh("ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", n + ".key")
ext = lambda body: w("e.cnf", body)
for n in ("ca", "leaf", "other", "resp", "resp2", "resp3", "rogue"): ec(n)
sh("req", "-x509", "-new", "-key", "ca.key", "-subj", "/CN=Ocsp Test CA", "-days", "36500", "-out", "ca.pem",
   "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign")
def issue(n, cn, extra, signer="ca", cafile="ca.pem", serial="1000"):
    sh("req", "-new", "-key", n + ".key", "-subj", "/CN=" + cn, "-out", n + ".csr")
    ext(extra)
    sh("x509", "-req", "-in", n + ".csr", "-CA", cafile, "-CAkey", signer + ".key", "-set_serial", serial,
       "-days", "36500", "-extfile", "e.cnf", "-out", n + ".pem")
issue("leaf", "localhost", "subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\n", serial="4097")
issue("other", "other.example", "subjectAltName=DNS:other.example\nbasicConstraints=CA:FALSE\n", serial="4098")
issue("resp", "Ocsp Test Responder", "extendedKeyUsage=OCSPSigning\nbasicConstraints=CA:FALSE\n", serial="4099")
issue("resp2", "Responder Without EKU", "basicConstraints=CA:FALSE\n", serial="4100")
sh("req", "-new", "-key", "resp3.key", "-subj", "/CN=Expired Responder", "-out", "resp3.csr")
ext("extendedKeyUsage=OCSPSigning\nbasicConstraints=CA:FALSE\n")
sh("x509", "-req", "-in", "resp3.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-set_serial", "4101", "-not_before", "20200101000000Z",
   "-not_after", "20200201000000Z", "-extfile", "e.cnf", "-out", "resp3.pem")
sh("pkcs8", "-topk8", "-nocrypt", "-in", "leaf.key", "-out", "leaf8.key")
sh("req", "-x509", "-new", "-key", "rogue.key", "-subj", "/CN=Rogue Responder", "-days", "36500", "-out", "rogue.pem",
   "-addext", "extendedKeyUsage=OCSPSigning")
w("idx_good", "V\t99991231235959Z\t\t1001\tunknown\t/CN=localhost\nV\t99991231235959Z\t\t1002\tunknown\t/CN=other.example\n")
# серийные номера в index — шестнадцатеричные: 4097 = 0x1001, 4098 = 0x1002
w("idx_rev", "R\t99991231235959Z\t260101000000Z\t1001\tunknown\t/CN=localhost\nV\t99991231235959Z\t\t1002\tunknown\t/CN=other.example\n")
w("idx_unk", "")
def resp(name, idx, cert, signer, skey, extra=()):
    sh("ocsp", "-issuer", "ca.pem", "-cert", cert, "-reqout", name + ".req")
    sh("ocsp", "-index", idx, "-CA", "ca.pem", "-rsigner", signer, "-rkey", skey, "-reqin", name + ".req",
       "-respout", name + ".der", "-ndays", "36500", *extra)
resp("good", "idx_good", "leaf.pem", "ca.pem", "ca.key", ["-resp_no_certs"])
resp("deleg", "idx_good", "leaf.pem", "resp.pem", "resp.key")
resp("revoked", "idx_rev", "leaf.pem", "ca.pem", "ca.key", ["-resp_no_certs"])
resp("unknown", "idx_unk", "leaf.pem", "ca.pem", "ca.key", ["-resp_no_certs"])
resp("other", "idx_good", "other.pem", "ca.pem", "ca.key", ["-resp_no_certs"])
resp("expresp", "idx_good", "leaf.pem", "resp3.pem", "resp3.key")
resp("noeku", "idx_good", "leaf.pem", "resp2.pem", "resp2.key")
resp("rogue", "idx_good", "leaf.pem", "rogue.pem", "rogue.key")
resp("keyid", "idx_good", "leaf.pem", "ca.pem", "ca.key", ["-resp_no_certs", "-resp_key_id"])
# сроки ответа openssl сам не даёт задать: stale (просрочен) и future (ещё не действует) — через cryptography
import datetime
from cryptography import x509 as cx
from cryptography.x509 import ocsp as co
from cryptography.hazmat.primitives import hashes, serialization
cacert = cx.load_pem_x509_certificate(r("ca.pem")); lf = cx.load_pem_x509_certificate(r("leaf.pem"))
cakey = serialization.load_pem_private_key(r("ca.key"), None)
def timed(name, this, nxt, h=hashes.SHA1()):
    bld = co.OCSPResponseBuilder().add_response(lf, cacert, h, co.OCSPCertStatus.GOOD, this, nxt, None, None)
    bld = bld.responder_id(co.OCSPResponderEncoding.NAME, cacert)
    open(os.path.join(d, name + ".der"), "wb").write(bld.sign(cakey, hashes.SHA256()).public_bytes(serialization.Encoding.DER))
D = datetime.datetime
timed("stale", D(2020, 1, 1), D(2020, 1, 8))
timed("future", D(2200, 1, 1), D(2200, 1, 8))
timed("sha256", D(2026, 1, 1), D(2126, 1, 1), hashes.SHA256())
def const(name, data):
    s = base64.b64encode(data).decode()
    parts = textwrap.wrap(s, 110)
    return "\t\t%s* = %s;\n" % (name, " +\n\t\t".join('"%s"' % p for p in parts))
def pem(name, n):
    s = "".join(r(n, "r").split("\n"))
    parts = textwrap.wrap(s, 110)
    return "\t\t%s* = %s;\n" % (name, " +\n\t\t".join('"%s"' % p for p in parts))
out = ["MODULE Crypto_devOcsp;\n"] if False else []
out.append("MODULE Crypto_devOcspData;\n(** Фикстуры OCSP для Crypto_devOcsp (ADR 0131). Сгенерированы Crypto_dev/Vectors/ocsp/make-ocsp-data.py (openssl 3.x).\n\tCa — корень; Leaf (serial 0x1001, localhost) и Other (0x1002) — листы; Resp — назначенный ответчик (OCSPSigning), Rogue — чужой\n\tсамоподписанный. Good/Revoked/Unknown — ответ корня о Leaf без сертификатов; Deleg — ответчик Resp с сертификатом в ответе;\n\tOther — good о Other; NoEku — назначенный ответчик без OCSPSigning; ExpResp — назначенный ответчик с истёкшим сертификатом; RogueResp — ответ Rogue; Stale — срок ответа прошёл (2020), Future — ещё не начался (2200), KeyId — ответчик назван хешем ключа, Sha256 — CertID с SHA-256. Ответы — DER в base64. *)\n\n\tCONST\n")
out.append(pem("CaPem", "ca.pem")); out.append(pem("LeafPem", "leaf.pem")); out.append(pem("OtherPem", "other.pem"))
out.append(pem("RespPem", "resp.pem"))
out.append(pem("LeafKeyPem", "leaf8.key"))
for n, f in (("Good", "good"), ("Deleg", "deleg"), ("Revoked", "revoked"), ("Unknown", "unknown"), ("Other", "other"), ("RogueResp", "rogue"), ("NoEku", "noeku"), ("ExpResp", "expresp"), ("Stale", "stale"), ("Future", "future"), ("KeyId", "keyid"), ("Sha256", "sha256")):
    out.append(const(n, r(f + ".der")))
out.append("\nEND Crypto_devOcspData.\n")
sys.stdout.write("\n".join(out))
