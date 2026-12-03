#!/usr/bin/env python3
"""Поиск зависимости от секрета по исходнику: ветвления и индексы массивов в горячих процедурах постоянного времени.

  tools/ct-scan.py            проверяет Crypto/Mod/FieldElement.cp (все процедуры), X25519.cp (ScalarMult, AgreementChecked) и
                              MLKEM.cp (арифметика, сжатие, CBD, кодирование, K-PKE) и MLDSA.cp (арифметика, NTT, упаковка)
  tools/ct-scan.py --self     самопроверка: IF по значению должен быть найден

Правила: в теле процедуры нет IF, WHILE, REPEAT, CASE, LOOP, EXIT (кроме `IF Trace` — константа FALSE) и нет индексов
массивов, кроме литералов, переменных цикла FOR и выражений от них (i, i + 1, pos DIV 8); индекс по значению поля или
байта ключа — таблица, зависящая от секрета. FOR с константными границами допустим. Это дополнение к замеру времени
(Crypto_devX25519.TestTimingIndependence), не замена: компилятор может вставить ветвь сам.
"""
import re, sys

# (файл, процедуры или None — все, имена индексов от счётчиков цикла и открытых смещений, процедуры, где WHILE по открытым
# размерам допустим)
TARGETS = [
    ("Crypto/Mod/FieldElement.cp", None, set(), set()),
    ("Crypto/Mod/X25519.cp", {"ScalarMult", "AgreementChecked"}, set(), set()),
    # ML-KEM: арифметика, сжатие, выборка CBD, кодирование и K-PKE над секретом; WHILE — только ступени NTT и упаковка
    # битов по открытой ширине d; индексы — счётчики и открытые смещения. Выборка из XOF (SampleNTT) и проверки
    # ключей идут по открытым данным и не просматриваются.
    ("Crypto/Mod/MLKEM.cp", {"Red", "AddQ", "SubQ", "Compress", "Decompress", "NTT", "INTT", "MulAcc", "PolyAdd",
        "Cbd", "ByteEncode", "ByteDecode", "KpkeKeyGen", "KpkeEncrypt", "KpkeDecrypt"},
        {"i", "l", "s", "pos", "nb", "ofs", "ekOfs", "rOfs", "k", "d", "du", "dv", "nn"},
        {"NTT", "INTT", "ByteEncode", "ByteDecode"}),
    # ML-DSA: арифметика по модулю q, знак и норма масками, NTT, умножение матрицы, упаковка битов. Не просматриваются:
    # отбраковка (ExpandS, SignW) ветвится по значениям, не раскрывающим секрет, как в стандарте; Decompose и UseHint
    # ветвятся по открытому параметру gamma2 (UseHint — только при проверке подписи, по открытым данным).
    ("Crypto/Mod/MLDSA.cp", {"Red", "Mul", "Add", "Sub", "Rep", "Center", "Abs", "Over", "NTT", "INTT", "MatVec",
        "PackBits", "UnpackBits"},
        {"i", "l", "s", "j", "k", "m", "w", "par", "ofs"},
        {"NTT", "INTT", "PackBits", "UnpackBits"}),
    # SLH-DSA: секрет (sk_seed, sk_prf) входит только в хеши и в HMAC; ветвления и индексы — по номерам циклов, открытым
    # параметрам набора и цифрам, взятым из дайджеста сообщения (он есть в подписи). Не просматриваются Thash, PrfMsg, Hmac и
    # ForsNode: их IF выбирает семейство хеша (SHAKE или SHA-2), размер блока и высоту узла — открытые параметры набора.
    ("Crypto/Mod/SLHDSA.cp", {"Prf", "Chain", "WotsPkGen", "WotsSign", "ForsSign"},
        {"i", "j", "q", "n", "a", "o", "z", "k", "ind", "idx", "block", "hl", "klen", "olen", "mlen", "pad", "oofs", "sofs",
         "mofs", "xofs", "s"},
        set()),
]

# Параметры-смещения, которые вызывающий задаёт сам (позиция в байтах входа), а не секрет.
PUBLIC_INDEX = {"index"}

def strip_comments(s):
    out, depth, i = [], 0, 0
    while i < len(s):
        if s.startswith("(*", i): depth += 1; i += 2; continue
        if s.startswith("*)", i) and depth: depth -= 1; i += 2; continue
        if depth == 0: out.append(s[i])
        i += 1
    return "".join(out)

def procedures(text):
    for m in re.finditer(r"PROCEDURE\s+(?:\(.*?\)\s*)?([A-Za-z0-9_]+)\*?[^;]*;(.*?)END\s+\1\s*;", text, re.S):
        yield m.group(1), m.group(2)

def check(name, body, public=frozenset(), allow_while=False):
    bad = []
    for kw in ("WHILE", "REPEAT", "CASE", "LOOP", "EXIT"):
        if kw == "WHILE" and allow_while: continue
        if re.search(r"\b%s\b" % kw, body): bad.append(kw)
    for m in re.finditer(r"\bIF\b(.*?)\bTHEN\b", body, re.S):
        if m.group(1).strip() != "Trace": bad.append("IF " + m.group(1).strip()[:40])
    loopvars = set(re.findall(r"\bFOR\s+(\w+)\s*:=", body))
    for m in re.finditer(r"(\w+)\s*\[([^\]]+)\]", body):
        idx = m.group(2)
        names = set(re.findall(r"[A-Za-z_]\w*", idx)) - {"DIV", "MOD"}
        if names - loopvars - PUBLIC_INDEX - public:
            bad.append("индекс [%s] в %s" % (idx.strip(), m.group(1)))
    return bad

def main():
    if "--self" in sys.argv:
        assert check("t", "IF a[0] = 1 THEN x := 1 END; y := t[k]") , "самопроверка не нашла IF"
        assert not check("t", "x := a[i + 1]", {"i"}), "открытый индекс принят"
        print("самопроверка: ок"); return 0
    rc = 0
    scanned = []
    for path, only, public, whiles in TARGETS:
        text = strip_comments(open(path, encoding="utf-8").read())
        for name, body in procedures(text):
            if only is not None and name not in only: continue
            scanned.append(name)
            bad = check(name, body, public, name in whiles)
            if bad:
                rc = 1; print("%s: %s: %s" % (path, name, "; ".join(bad)))
    print("ct-scan:", "найдено" if rc else "чисто", "(процедур просмотрено: %d)" % len(scanned))
    return rc

sys.exit(main())
