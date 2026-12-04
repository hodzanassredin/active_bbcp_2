#!/usr/bin/env python3
"""Собрать Actor_dev/Mod/VTlsData.cp: корень и узлы a, b, c для тестов ActorVTls — ECDSA P-256 и P-384 (CNSA),
имя узла в SAN; чужой корень с узлом a; чужой ключ к сертификату a; вторые сертификаты a и b (ANext, BNext) для
смены сертификата без перезапуска. Выдаёт tools/vtls-certs.sh.

    python3 -I Actor_dev/Vectors/make-vtls-data.py

Нужен openssl. Ключи тестовые: они в исходнике теста и больше нигде.
"""
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
OUT = HERE.parent / "Mod" / "VTlsData.cp"
FILES = [("Root", "ca.pem"), ("ACert", "a.pem"), ("AKey", "a.key"), ("BCert", "b.pem"), ("BKey", "b.key"), ("CCert", "c.pem"), ("CKey", "c.key"),
         ("ForeignRoot", "foreign-ca.pem"), ("ForeignACert", "foreign-a.pem"), ("ForeignAKey", "foreign-a.key"),
         ("StolenAKey", "stolen-a.key"),
         ("ANextCert", "a-next.pem"), ("ANextKey", "a-next.key"), ("BNextCert", "b-next.pem"), ("BNextKey", "b-next.key")]


def consts(d, suffix):
    out = []
    for name, f in FILES:
        pem = (d / f).read_text().strip().replace("\n", "")
        chunks = [pem[i:i + 120] for i in range(0, len(pem), 120)]
        for i, c in enumerate(chunks):
            head = f"\t\t{name}{suffix}* = " if i == 0 else "\t\t"
            tail = ";" if i == len(chunks) - 1 else " +"
            out.append(f'{head}"{c}"{tail}')
        out.append("")
    return out


def main():
    out = ["MODULE Actor_devVTlsData;",
           "(** Корень и узлы a, b, c для тестов ActorVTls: ECDSA P-256 (без суффикса) и P-384 для CNSA (суффикс 384), имя в SAN;",
           "\tчужой корень и узел a от него (ForeignA); чужой ключ к сертификату a (StolenAKey); вторые сертификаты a и b (ANext, BNext)",
           "\tдля смены сертификата без перезапуска. Сгенерировано",
           "\tActor_dev/Vectors/make-vtls-data.py (tools/vtls-certs.sh); ключи тестовые. *)",
           "", "\tCONST"]
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        for flag, suffix in (([], ""), (["--cnsa"], "384")):
            d = t / (suffix or "256")
            subprocess.run(["sh", str(ROOT / "tools" / "vtls-certs.sh"), *flag, str(d), "a", "b", "c"],
                           check=True, capture_output=True)
            out += consts(d, suffix)
    out.append("END Actor_devVTlsData.")
    OUT.write_text("\n".join(out) + "\n")
    print("написано", OUT)


if __name__ == "__main__":
    main()
