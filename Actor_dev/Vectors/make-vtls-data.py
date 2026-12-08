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
         ("ANextCert", "a-next.pem"), ("ANextKey", "a-next.key"), ("BNextCert", "b-next.pem"), ("BNextKey", "b-next.key"),
         # промежуточный центр под корнем (ADR 0111): Ica; узлы от него (в файле лист и Ica); CRL центра
         ("Ica", "ica.pem"), ("IACert", "i-a.pem"), ("IAKey", "i-a.key"), ("IBCert", "i-b.pem"), ("IBKey", "i-b.key"),
         ("ICCert", "i-c.pem"), ("ICKey", "i-c.key"), ("CrlIcaA", "crl-ica-a.pem"), ("CrlIcaB", "crl-ica-b.pem"),
         ("CrlIcaC", "crl-ica-c.pem"), ("CrlIcaEmpty", "crl-ica-empty.pem"), ("CrlIcaX", "crl-ica-x.pem"),
         # центр на 10 лет и узел b от него: срок цепочки кончается раньше срока листа
         ("ISBCert", "is-b.pem"), ("ISBKey", "is-b.key"),
         # CRL корня с самим центром ica (отзыв центра); цепочка глубже двух уровней корень -> IcaL1 -> IcaL2 -> лист J (в файле лист, IcaL2,
         # IcaL1), CRL корня с IcaL1, CRL IcaL1 с IcaL2 и без отозванных, CRL IcaL2 (с листом b и пустой); PL — нарушен pathlen, JF — звено подписано чужим
         # ключом, JS — центр на 10 лет, JE — центр с истёкшим сроком (ADR 0118)
         ("CrlRootIca", "crl-root-ica.pem"), ("IcaL1", "ica-l1.pem"), ("IcaL2", "ica-l2.pem"),
         ("JACert", "j-a.pem"), ("JAKey", "j-a.key"), ("JBCert", "j-b.pem"), ("JBKey", "j-b.key"),
         ("CrlRootL1", "crl-root-l1.pem"), ("CrlL1L2", "crl-l1-l2.pem"), ("CrlL1Empty", "crl-l1-empty.pem"), ("CrlL2B", "crl-l2-b.pem"), ("CrlL2Empty", "crl-l2-empty.pem"),
         ("PLBCert", "pl-b.pem"), ("PLBKey", "pl-b.key"), ("JFBCert", "jf-b.pem"), ("JFBKey", "jf-b.key"),
         ("JSBCert", "js-b.pem"), ("JSBKey", "js-b.key"), ("JEBCert", "je-b.pem"), ("JEBKey", "je-b.key")]


# только P-256: сертификаты узлов с несвоевременным сроком (AExpired, AFuture, BExpired, BFuture) и CRL корня (CrlA/B/C — отзыв узла;
# CrlEmpty — без отозванных; CrlExpired — вышел nextUpdate; CrlForeign — чужой издатель; CrlForged — имя корня, чужая подпись)
EXTRA = [("AExpiredCert", "a-expired.pem"), ("AExpiredKey", "a-expired.key"), ("AFutureCert", "a-future.pem"),
         ("AFutureKey", "a-future.key"), ("BExpiredCert", "b-expired.pem"), ("BExpiredKey", "b-expired.key"), ("BFutureCert", "b-future.pem"),
         ("BFutureKey", "b-future.key"), ("CrlA", "crl-a.pem"), ("CrlB", "crl-b.pem"), ("CrlC", "crl-c.pem"),
         ("CrlEmpty", "crl-empty.pem"), ("CrlExpired", "crl-expired.pem"), ("CrlForeign", "crl-foreign.pem"),
         ("CrlForged", "crl-forged.pem"),
         # цепочка с RSA-подписями (RSA-корень, RSA-центр, лист ECDSA); CRL центра подписан RSA
         ("RsaRoot", "rsa-ca.pem"), ("RsaIca", "rsa-ica.pem"), ("RsaACert", "rsa-a.pem"), ("RsaAKey", "rsa-a.key"),
         ("RsaBCert", "rsa-b.pem"), ("RsaBKey", "rsa-b.key"), ("CrlRsaA", "crl-rsa-a.pem"), ("CrlRsaB", "crl-rsa-b.pem"),
         ("CrlRsaIca", "crl-rsa-ica.pem"),
         # девять (KB) и восемь (K8B) промежуточных центров под корнем (предел глубины): лист и центры снизу вверх в файле
         ("KBCert", "k-b.pem"), ("KBKey", "k-b.key"), ("K8BCert", "k8-b.pem"), ("K8BKey", "k8-b.key")]


def consts(d, suffix, files=FILES):
    out = []
    for name, f in files:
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
           "\tдля смены сертификата без перезапуска; сертификаты a и b с истёкшим и не наступившим сроком (AExpired, AFuture, BExpired, BFuture) и CRL корня",
           "\t(Crl*: отзыв узла, пустой, истёкший, чужой издатель, подделанная подпись) только для P-256. Промежуточный центр",
           "\tIca, узлы от него (IA, IB, IC; в файле лист и Ica) и CRL центра (CrlIca, CrlIcaEmpty) — для P-256 и P-384; цепочка с RSA-подписями",
           "\t(Rsa и CrlRsa с суффиксами) — только P-256. Отзыв центра корнем (CrlRootIca), цепочка корень, IcaL1, IcaL2, лист (J*; PL, JF, JS, JE —",
           "\tнарушенный pathlen, чужая подпись звена, короткий и истёкший срок центра), девять центров подряд (KB, P-256). Сгенерировано",
           "\tActor_dev/Vectors/make-vtls-data.py (tools/vtls-certs.sh); ключи тестовые. *)",
           "", "\tCONST"]
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        for flag, suffix in (([], ""), (["--cnsa"], "384")):
            d = t / (suffix or "256")
            subprocess.run(["sh", str(ROOT / "tools" / "vtls-certs.sh"), *flag, str(d), "a", "b", "c"],
                           check=True, capture_output=True)
            out += consts(d, suffix)
            if not suffix:
                out += consts(d, suffix, EXTRA)
    out.append("END Actor_devVTlsData.")
    OUT.write_text("\n".join(out) + "\n")
    print("написано", OUT)


if __name__ == "__main__":
    main()
