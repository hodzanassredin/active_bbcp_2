#!/usr/bin/env python3
"""Генератор Web/Mod/BrotliDict.cp: статический словарь brotli (RFC 7932, приложение A, 122 784 байта), таблица
преобразований слов (приложение B, 121 преобразование) и таблицы контекста (раздел 7.1) — берутся из системной
libbrotlicommon (независимая реализация, данные те же, что в RFC). Запуск из корня репозитория:

    python3 Web_dev/Vectors/make-brotli-dict.py > Web/Mod/BrotliDict.cp

Проверка: sha256 словаря сверяется с известной суммой RFC (приложение A).
"""
import ctypes, hashlib, sys

lib = ctypes.CDLL("libbrotlicommon.so.1")

class Dict(ctypes.Structure):
    _fields_ = [("size_bits_by_length", ctypes.c_uint8 * 32), ("offsets_by_length", ctypes.c_uint32 * 32),
                ("data_size", ctypes.c_size_t), ("data", ctypes.POINTER(ctypes.c_uint8))]

class Tr(ctypes.Structure):
    _fields_ = [("prefix_suffix_size", ctypes.c_uint16), ("prefix_suffix", ctypes.POINTER(ctypes.c_uint8)),
                ("prefix_suffix_map", ctypes.POINTER(ctypes.c_uint16)), ("num_transforms", ctypes.c_uint32),
                ("transforms", ctypes.POINTER(ctypes.c_uint8)), ("params", ctypes.POINTER(ctypes.c_uint8)),
                ("cutOffTransforms", ctypes.c_int16 * 10)]

lib.BrotliGetDictionary.restype = ctypes.POINTER(Dict)
lib.BrotliGetTransforms.restype = ctypes.POINTER(Tr)
d = lib.BrotliGetDictionary().contents
data = bytes(d.data[i] for i in range(d.data_size))
assert len(data) == 122784
# RFC 7932, приложение A: SHA-256 словаря
assert hashlib.sha256(data).hexdigest() == "20e42eb1b511c21806d4d227d07e5dd06877d8ce7b3a817f378f313653f35c70", "словарь не тот"
nd = [d.size_bits_by_length[i] for i in range(32)]
t = lib.BrotliGetTransforms().contents
assert t.num_transforms == 121
ps = bytes(t.prefix_suffix[i] for i in range(t.prefix_suffix_size))
def pstr(idx):
    off = t.prefix_suffix_map[idx]
    n = ps[off]
    return ps[off + 1: off + 1 + n]
trs = []
for i in range(121):
    p, ty, s = t.transforms[3 * i], t.transforms[3 * i + 1], t.transforms[3 * i + 2]
    trs.append((pstr(p), ty, pstr(s)))
lut = ctypes.c_uint8 * 2048
ctx = bytes(lut.in_dll(lib, "_kBrotliContextLookupTable"))

def hexs(b):
    return "".join("%02X" % x for x in b)

o = sys.stdout
o.write("MODULE WebBrotliDict;\n")
o.write("(** Данные brotli (RFC 7932): статический словарь (приложение A, 122 784 байта), 121 преобразование слов (приложение B)\n"
        "\tи таблицы контекста (раздел 7.1). Сгенерировано Web_dev/Vectors/make-brotli-dict.py из libbrotlicommon (SHA-256\n"
        "\tсловаря сверен с RFC); вручную не править. Заполняется при загрузке модуля, дальше только чтение. *)\n\n")
o.write("\tCONST\n\t\tsize* = %d;\n\t\tnTransforms* = 121;\n\n" % len(data))
o.write("\tVAR\n\t\tdata-: ARRAY size OF BYTE;\n")
o.write("\t\tndBits-: ARRAY 25 OF INTEGER;\t\t(** NDBITS по длине слова 4..24 (0 — длины нет) *)\n")
o.write("\t\toffset-: ARRAY 25 OF INTEGER;\t\t(** DOFFSET по длине слова *)\n")
o.write("\t\tprefix-, suffix-: ARRAY nTransforms, 9 OF BYTE;\t(** приставка и окончание: [0] — длина, дальше байты *)\n")
o.write("\t\tkind-: ARRAY nTransforms OF INTEGER;\t(** 0 — как есть, 1..9 — без последних k, 10 — первая заглавная, 11 — все\n"
        "\t\t\tзаглавные, 12..20 — без первых k-11 *)\n")
o.write("\t\tctx-: ARRAY 2048 OF BYTE;\t\t(** таблица контекста: режим * 512 + p1 и режим * 512 + 256 + p2 (режимы LSB6, MSB6, UTF8, Signed) *)\n")
o.write("\t\tfill: INTEGER;\n\n")
o.write("\tPROCEDURE Dig (c: SHORTCHAR): INTEGER;\n\tBEGIN\n\t\tIF c <= \"9\" THEN RETURN ORD(c) - 48 ELSE RETURN ORD(c) - 55 END\n\tEND Dig;\n\n")
o.write("\tPROCEDURE D (IN h: ARRAY OF SHORTCHAR);\n\t\tVAR i: INTEGER;\n\tBEGIN\n\t\ti := 0;\n"
        "\t\tWHILE h[i] # 0X DO data[fill] := SHORT(SHORT(Dig(h[i]) * 16 + Dig(h[i + 1]))); INC(fill); INC(i, 2) END\n\tEND D;\n\n")
o.write("\tPROCEDURE C (IN h: ARRAY OF SHORTCHAR);\n\t\tVAR i: INTEGER;\n\tBEGIN\n\t\ti := 0;\n"
        "\t\tWHILE h[i] # 0X DO ctx[fill] := SHORT(SHORT(Dig(h[i]) * 16 + Dig(h[i + 1]))); INC(fill); INC(i, 2) END\n\tEND C;\n\n")
o.write("\tPROCEDURE T (i: INTEGER; IN p: ARRAY OF SHORTCHAR; k: INTEGER; IN s: ARRAY OF SHORTCHAR);\n\t\tVAR j: INTEGER;\n\tBEGIN\n"
        "\t\tj := 0; WHILE p[j * 2] # 0X DO prefix[i, j + 1] := SHORT(SHORT(Dig(p[j * 2]) * 16 + Dig(p[j * 2 + 1]))); INC(j) END;\n"
        "\t\tprefix[i, 0] := SHORT(SHORT(j));\n"
        "\t\tj := 0; WHILE s[j * 2] # 0X DO suffix[i, j + 1] := SHORT(SHORT(Dig(s[j * 2]) * 16 + Dig(s[j * 2 + 1]))); INC(j) END;\n"
        "\t\tsuffix[i, 0] := SHORT(SHORT(j)); kind[i] := k\n\tEND T;\n\n")
CH = 2000
chunks = [data[i:i + CH // 2] for i in range(0, len(data), CH // 2)]
# процедуры по 32 вызова — не раздувать одну процедуру
per = 32
for pi in range(0, len(chunks), per):
    o.write("\tPROCEDURE Data%d;\n\tBEGIN\n" % (pi // per))
    for c in chunks[pi:pi + per]:
        o.write('\t\tD("%s");\n' % hexs(c))
    o.write("\tEND Data%d;\n\n" % (pi // per))
o.write("\tPROCEDURE Init;\n\t\tVAR i, off: INTEGER;\n\tBEGIN\n\t\tfill := 0;\n")
for pi in range(0, len(chunks), per):
    o.write("\t\tData%d;\n" % (pi // per))
o.write("\t\tASSERT(fill = size, 100);\n\t\tfill := 0;\n")
for i in range(0, 2048, 256):
    o.write('\t\tC("%s");\n' % hexs(ctx[i:i + 256]))
for i, (p, ty, s) in enumerate(trs):
    assert len(p) <= 8 and len(s) <= 8 and ty <= 20
    o.write('\t\tT(%d, "%s", %d, "%s");\n' % (i, hexs(p), ty, hexs(s)))
o.write("\t\t(* NDBITS (RFC 7932, раздел 8) *)\n")
for L in range(4, 25):
    o.write("\t\tndBits[%d] := %d;\n" % (L, nd[L]))
o.write("\t\toff := 0;\n\t\tFOR i := 4 TO 24 DO offset[i] := off; off := off + i * ASH(1, ndBits[i]) END;\n"
        "\t\tASSERT(off = size, 101)\n\tEND Init;\n\n")
o.write("BEGIN\n\tInit\nEND WebBrotliDict.\n")
