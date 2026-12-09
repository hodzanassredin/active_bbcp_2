#!/usr/bin/env python3
"""Генератор Web_dev/Mod/ZstdData.cp и Web_dev/Mod/BrotliData.cp: потоки zstd (системная утилита zstd, эталонная
реализация) и brotli (python brotli — эталонная библиотека Google) с исходными данными. Запуск из корня репозитория:

    python3 Web_dev/Vectors/make-zb-data.py zstd > Web_dev/Mod/ZstdData.cp
    python3 Web_dev/Vectors/make-zb-data.py br > Web_dev/Mod/BrotliData.cp

Get(i): имя, исходные данные (hex; пусто при gen > 0), сжатые (hex), gen — если больше 0, исходные данные — Lines(gen)
(строки «line <i>: value <i*i mod 97>», LF; тот же генератор в тестах).
Данные детерминированы.
"""
import subprocess, sys

def lcg(seed):
    x = seed
    while True:
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        yield x >> 8

WORDS = ("the of and to in is that for it as was with be by on not he this are or his from at which but have an "
         "had they you were their one all we can her has there been if more when will would who so no she other "
         "its may these two like him into time look than first could now people my made over did down only way "
         "find use water long little very after words called just where most know get through back much before "
         "go good new write our used me man too any day same right think also around another came come work three "
         "word must because does part even place well such here take why things help put years different away again "
         "off went old number great tell men say small every found still between name should home big give air line "
         "set own under read last never us left end along while might next sound below saw something thought both").split()

def text(n, seed=1):
    g = lcg(seed); out = []; size = 0
    while size < n:
        w = WORDS[next(g) % len(WORDS)]
        if next(g) % 11 == 0: w = w.capitalize() + "."
        out.append(w); size += len(w) + 1
    return (" ".join(out))[:n].encode()

def rnd(n, seed=7):
    g = lcg(seed); return bytes(next(g) & 255 for _ in range(n))

def lines(n):
    return b"".join(b"line %d: value %d\n" % (i, i * i % 97) for i in range(n))

def zstd(data, *args):
    # из файла: в кадре есть размер содержимого (из stdin — нет)
    import tempfile, os
    with tempfile.NamedTemporaryFile(delete=False) as f:
        f.write(data)
    try:
        return subprocess.run(["zstd", "-q", "-c"] + list(args) + [f.name], stdout=subprocess.PIPE, check=True).stdout
    finally:
        os.unlink(f.name)

def hexs(b):
    return "".join("%02X" % x for x in b)

def split(h, w=200):
    parts = [h[i:i + w] for i in range(0, len(h), w)] or [""]
    return " +\n\t\t\t".join('"%s"' % p for p in parts)

vec = []  # (name, plain or None, gen, comp)
mode = sys.argv[1]
if mode == "zstd":
    t3 = text(3000); r2 = rnd(2000); bin1 = bytes((i * 7 + (i >> 5)) % 256 for i in range(4000)) * 2
    vec.append(("empty", b"", 0, zstd(b"")))
    vec.append(("hello -1", b"hello, world", 0, zstd(b"hello, world", "-1")))
    for lv in ("-1", "-3", "-9", "-19"):
        vec.append(("text 3000 " + lv, t3, 0, zstd(t3, lv)))
    vec.append(("text 3000 --no-check", t3, 0, zstd(t3, "-3", "--no-check")))
    vec.append(("text 3000 --no-content-size", t3, 0, zstd(t3, "-3", "--no-content-size")))
    vec.append(("random 2000", r2, 0, zstd(r2, "-3")))
    vec.append(("rle 10000", b"a" * 10000, 0, zstd(b"a" * 10000, "-3")))
    vec.append(("binary 8000 -19", bin1, 0, zstd(bin1, "-19")))
    vec.append(("two frames", t3 + b"tail", 0, zstd(t3, "-3") + zstd(b"tail", "-1")))
    skip = bytes([0x50, 0x2A, 0x4D, 0x18, 5, 0, 0, 0]) + b"xxxxx"
    vec.append(("skippable + frame", t3, 0, skip + zstd(t3, "-3")))
    big = lines(8000)
    for lv in ("-1", "-19"):
        vec.append(("lines 8000 " + lv, None, 8000, zstd(big, lv)))
    vec.append(("lines 8000 -22 --ultra --long", None, 8000, zstd(big, "--ultra", "-22", "--long=27")))
    vec.append(("lines 8000 stream (no size)", None, 8000,
                subprocess.run("zstd -q -c -3 | cat", shell=True, input=big, stdout=subprocess.PIPE, check=True).stdout))
    mod = "Web_devZstdData"
    what = "Потоки zstd от системной утилиты zstd (эталонная реализация)"
else:
    import brotli
    t3 = text(3000); r2 = rnd(2000)
    prose = text(6000, seed=3)
    vec.append(("empty", b"", 0, brotli.compress(b"")))
    vec.append(("hello q11", b"hello, world", 0, brotli.compress(b"hello, world", quality=11)))
    vec.append(("dictionary words q11", b"the quick brown fox jumps over the lazy dog. The Lazy Dog's Home ", 0,
                brotli.compress(b"the quick brown fox jumps over the lazy dog. The Lazy Dog's Home ", quality=11)))
    for q in (0, 1, 2, 4, 5, 9, 11):
        vec.append(("text 3000 q%d" % q, t3, 0, brotli.compress(t3, quality=q)))
    vec.append(("prose 6000 q11 text mode", prose, 0, brotli.compress(prose, quality=11, mode=brotli.MODE_TEXT)))
    vec.append(("prose 6000 q11 font mode", prose, 0, brotli.compress(prose, quality=11, mode=brotli.MODE_FONT)))
    vec.append(("prose 6000 q11 lgwin 10", prose, 0, brotli.compress(prose, quality=11, lgwin=10)))
    vec.append(("random 2000 q5", r2, 0, brotli.compress(r2, quality=5)))
    vec.append(("random 2000 q11", r2, 0, brotli.compress(r2, quality=11)))
    vec.append(("rle 10000 q5", b"a" * 10000, 0, brotli.compress(b"a" * 10000, quality=5)))
    big = lines(8000)
    for q, w in ((1, 22), (5, 16), (11, 24)):
        vec.append(("lines 8000 q%d lgwin %d" % (q, w), None, 8000, brotli.compress(big, quality=q, lgwin=w)))
    mixed = text(40000, seed=9) + rnd(3000, seed=5) + bytes(range(256)) * 40
    vec.append(("mixed q11", mixed[:200], 0, brotli.compress(mixed[:200], quality=11)))
    vec.append(("utf8 q11", ("Привет, мир! Съешь же ещё этих мягких французских булок, да выпей чаю. " * 20).encode(), 0,
                brotli.compress(("Привет, мир! Съешь же ещё этих мягких французских булок, да выпей чаю. " * 20).encode(), quality=11)))
    mod = "Web_devBrotliData"
    what = "Потоки brotli от python brotli (эталонная библиотека Google)"

o = sys.stdout
o.write("MODULE %s;\n" % mod)
o.write("(** %s вместе с исходными данными.\n\tСгенерировано Web_dev/Vectors/make-zb-data.py; вручную не править. Get(i): имя, исходные данные (hex),\n"
        "\tсжатые данные (hex), gen > 0 — исходные данные строятся Lines(gen) в тесте. *)\n\n" % what)
o.write("\tCONST Count* = %d;\n\n" % len(vec))
o.write("\tPROCEDURE Get* (i: INTEGER; OUT name, plain, comp: ARRAY OF CHAR; OUT gen: INTEGER);\n\tBEGIN\n\t\tCASE i OF\n")
for i, (n, p, g, c) in enumerate(vec):
    o.write('\t\t| %d: name := "%s"; gen := %d;\n\t\t\tplain := %s;\n\t\t\tcomp := %s\n' % (i, n, g, split(hexs(p or b"")), split(hexs(c))))
o.write("\t\tEND\n\tEND Get;\n\nEND %s.\n" % mod)
