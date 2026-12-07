#!/usr/bin/env python3
"""Генератор Web_dev/Mod/DeflateData.cp: потоки deflate/zlib/gzip, сжатые python zlib и gzip
(независимая реализация), с исходными данными. Запуск из корня репозитория:

    python3 Web_dev/Vectors/make-deflate-data.py > Web_dev/Mod/DeflateData.cp

Формат Get(i): имя, исходные байты (hex), сжатые байты (hex), формат (0 raw, 1 zlib, 2 gzip).
Все данные детерминированы (генератор LCG), чтобы вывод не менялся между запусками.
"""
import gzip, io, zlib

def lcg(seed):
    x = seed
    while True:
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        yield x >> 8

WORDS = ("the of and to in is that for it as was with be by on not he this are or his from at which but have an "
         "had they you were their one all we can her has there been if more when will would who so no she other "
         "its may these two like him into time has look than first could been now people my made over did down "
         "only way find use may water long little very after words called just where most know get through back "
         "much before go good new write our used me man too any day same right look think also around another "
         "came come work three word must because does part even place well such here take why things help put "
         "years different away again off went old number great tell men say small every found still between name "
         "should home big give air line set own under read last never us left end along while might next sound "
         "below saw something thought both few those always looked show large often together asked house don't "
         "world going want school important until form food keep children feet land side without boy once animals "
         "life enough took sometimes four head above kind began almost live page got earth need far hand high "
         "year mother light country father let night picture being study second soon story since white ever paper "
         "hard near sentence better best across during today however sure knew try told young sun thing whole hear").split()

def text(n, seed=1):
    g = lcg(seed); out = []; size = 0
    while size < n:
        w = WORDS[next(g) % len(WORDS)]
        out.append(w); size += len(w) + 1
    return (" ".join(out) + " ")[:n].encode()

def rnd(n, seed=7):
    g = lcg(seed)
    return bytes(next(g) & 255 for _ in range(n))

def raw(data, level=6, strategy=zlib.Z_DEFAULT_STRATEGY):
    c = zlib.compressobj(level, zlib.DEFLATED, -15, 9, strategy)
    return c.compress(data) + c.flush()

def gz(data, level=6, name=None, mtime=0):
    b = io.BytesIO()
    with gzip.GzipFile(filename=name or "", mode="wb", fileobj=b, compresslevel=level, mtime=mtime) as f:
        f.write(data)
    return b.getvalue()

def sync_msgs(msgs, level=6):
    c = zlib.compressobj(level, zlib.DEFLATED, -15, 9)
    return [c.compress(m) + c.flush(zlib.Z_SYNC_FLUSH) for m in msgs]

vec = []
def add(name, plain, comp, fmt):
    vec.append((name, plain, comp, fmt))

t3 = text(3000); z2k = bytes(2000); r1500 = rnd(1500); t200 = text(200, 5)
mixed = text(1500, 3) + rnd(300, 9) + bytes(400) + text(900, 4)
add("empty gzip", b"", gz(b""), 2)
add("empty zlib", b"", zlib.compress(b""), 1)
add("empty raw", b"", raw(b""), 0)
add("hello gzip", b"hello, world", gz(b"hello, world"), 2)
add("hello zlib", b"hello, world", zlib.compress(b"hello, world"), 1)
add("hello raw", b"hello, world", raw(b"hello, world"), 0)
for lv in (0, 1, 6, 9):
    add("text zlib %d" % lv, t3, zlib.compress(t3, lv), 1)
for lv in (1, 6, 9):
    add("text gzip %d" % lv, t3, gz(t3, lv), 2)
    add("text raw %d" % lv, t3, raw(t3, lv), 0)
add("zeros gzip", z2k, gz(z2k), 2)
add("zeros raw", z2k, raw(z2k), 0)
add("random stored", r1500, raw(r1500), 0)
add("random zlib", r1500, zlib.compress(r1500), 1)
add("fixed raw", t200, raw(t200, 9, zlib.Z_FIXED), 0)
add("fixed zlib", t200, zlib.compress(t200, 9), 1)
add("huffman only", t3, raw(t3, 6, zlib.Z_HUFFMAN_ONLY), 0)
add("rle", mixed, raw(mixed, 6, zlib.Z_RLE), 0)
add("mixed gzip", mixed, gz(mixed), 2)
add("gzip with name", t200, gz(t200, 6, name="a.txt", mtime=1234567), 2)
add("gzip two members", t200 + z2k, gz(t200) + gz(z2k), 2)
m = sync_msgs([t200, t200])
add("sync msg1", t200, m[0], 0)
add("sync msg2 (needs history)", t200, m[1], 0)

def hexs(b):
    return b.hex().upper()

def cp(s):
    # строковая константа из кусков по 100 символов
    if not s:
        return '""'
    parts = [s[i:i + 100] for i in range(0, len(s), 100)]
    return " +\n\t\t\t".join('"%s"' % p for p in parts)

print("MODULE Web_devDeflateData;")
print("(** Потоки deflate/zlib/gzip от python zlib и gzip (независимая реализация) вместе с исходными данными.")
print("\tСгенерировано Web_dev/Vectors/make-deflate-data.py; вручную не править. Get(i): имя, исходные данные (hex),")
print("\tсжатые данные (hex), формат (0 raw, 1 zlib, 2 gzip). *)")
print()
print("\tCONST Count* = %d;" % len(vec))
print()
print("\tPROCEDURE Get* (i: INTEGER; OUT name, plain, comp: ARRAY OF CHAR; OUT fmt: INTEGER);")
print("\tBEGIN")
print("\t\tCASE i OF")
for i, (n, p, c, f) in enumerate(vec):
    print("\t\t| %d: name := \"%s\"; fmt := %d;" % (i, n, f))
    print("\t\t\tplain := %s;" % cp(hexs(p)))
    print("\t\t\tcomp := %s" % cp(hexs(c)))
print("\t\tEND")
print("\tEND Get;")
print()
print("END Web_devDeflateData.")
