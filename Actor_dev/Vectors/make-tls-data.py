#!/usr/bin/env python3
"""Собрать Actor_dev/Mod/TlsData.cp: корень и два узла (A, B) для
Actor_devTls — ECDSA P-256, имя узла в SAN, срок 10 лет.

    python3 -I Actor_dev/Vectors/make-tls-data.py

Нужен openssl. Ключи тестовые: они в исходнике теста и больше нигде.
"""
import hashlib
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE.parent / "Mod" / "TlsData.cp"
DAYS = "3650"


def run(*args):
    subprocess.run(["openssl", *args], check=True, capture_output=True)


def main():
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        run("ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", str(d / "ca.key"))
        run("req", "-x509", "-new", "-key", str(d / "ca.key"), "-sha256", "-days", DAYS,
            "-subj", "/CN=Actor_devTls Root",
            "-addext", "basicConstraints=critical,CA:TRUE",
            "-addext", "keyUsage=critical,keyCertSign,cRLSign", "-out", str(d / "ca.pem"))
        consts = [("RootPem", (d / "ca.pem").read_text())]
        fps = []
        for node in ("A", "B"):
            key, csr, pem, ext = (d / f"{node}.{x}" for x in ("key", "csr", "pem", "ext"))
            run("ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", str(key))
            run("req", "-new", "-key", str(key), "-subj", f"/CN={node}", "-out", str(csr))
            ext.write_text("basicConstraints=critical,CA:FALSE\n"
                           "keyUsage=critical,digitalSignature\n"
                           "extendedKeyUsage=serverAuth,clientAuth\n"
                           f"subjectAltName=DNS:{node}\n")
            run("x509", "-req", "-in", str(csr), "-CA", str(d / "ca.pem"), "-CAkey", str(d / "ca.key"),
                "-CAcreateserial", "-days", DAYS, "-sha256", "-extfile", str(ext), "-out", str(pem))
            der = subprocess.run(["openssl", "x509", "-in", str(pem), "-outform", "DER"],
                                 check=True, capture_output=True).stdout
            fps.append((node, hashlib.sha256(der).hexdigest()))
            consts.append((f"{node}CertPem", pem.read_text()))
            consts.append((f"{node}KeyPem", key.read_text()))
    out = ["MODULE Actor_devTlsData;",
           "(** Корень и узлы A, B для Actor_devTls (ECDSA P-256, имя в SAN, срок",
           "\t10 лет). Сгенерировано Actor_dev/Vectors/make-tls-data.py; ключи",
           "\tтестовые. Отпечаток — SHA-256 DER сертификата, hex. *)",
           "", "\tCONST"]
    for name, fp in fps:
        out.append(f'\t\t{name}Fp* = "{fp}";')
    out.append("")
    for const, text in consts:
        pem = text.strip().replace("\n", "")
        chunks = [pem[i:i + 120] for i in range(0, len(pem), 120)]
        for i, c in enumerate(chunks):
            head = f"\t\t{const}* = " if i == 0 else "\t\t"
            tail = ";" if i == len(chunks) - 1 else " +"
            out.append(f'{head}"{c}"{tail}')
        out.append("")
    out.append("END Actor_devTlsData.")
    OUT.write_text("\n".join(out) + "\n")
    print("написано", OUT)


if __name__ == "__main__":
    main()
