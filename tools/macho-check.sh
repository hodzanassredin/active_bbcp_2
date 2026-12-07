#!/bin/sh
# Проверка формата Mach-O без запуска (заготовка под подсистему macOS x86-64, ADR 0129).
#
#   tools/macho-check.sh <файл> [<файл>...]   # заголовок, сегменты, команды загрузки, libSystem
#   tools/macho-check.sh --selftest [<файл>]  # самопроверка: собственный образец, плюс <файл> (любой Mach-O)
#
# Разбор — собственный, на python3 (стандартные модули), поэтому работает на любом хосте.
# Если есть llvm-objdump или otool, их разбор печатается рядом (сверка).
# Код выхода: 0 — все файлы корректны; 1 — найдена ошибка; 2 — неверный вызов.
# Проверяется: магия (64-бит, fat — по срезам), cputype x86_64/arm64, filetype (EXECUTE/DYLIB/BUNDLE/OBJECT),
# согласованность ncmds/sizeofcmds, сегменты (EXECUTE: __PAGEZERO, __TEXT, __LINKEDIT; сегмент в пределах файла),
# точка входа (LC_MAIN или LC_UNIXTHREAD) для EXECUTE, LC_LOAD_DYLIB /usr/lib/libSystem.B.dylib для EXECUTE и DYLIB.
set -u
[ $# -ge 1 ] || { sed -n 2,6p "$0" >&2; exit 2; }
PY=$(cat <<'PYEOF'
import struct, sys, os

CPU = {7: 'i386', 0x01000007: 'x86_64', 12: 'arm', 0x0100000c: 'arm64'}
FT = {1: 'OBJECT', 2: 'EXECUTE', 6: 'DYLIB', 8: 'BUNDLE', 9: 'DYLIB_STUB'}
LC = {0x19: 'SEGMENT_64', 0x1: 'SEGMENT', 0x2: 'SYMTAB', 0xb: 'DYSYMTAB', 0xc: 'LOAD_DYLIB', 0xd: 'ID_DYLIB',
      0xe: 'LOAD_DYLINKER', 0x1b: 'UUID', 0x32: 'BUILD_VERSION', 0x24: 'VERSION_MIN_MACOSX',
      0x80000028: 'MAIN', 0x5: 'UNIXTHREAD', 0x26: 'FUNCTION_STARTS', 0x29: 'DATA_IN_CODE',
      0x2a: 'SOURCE_VERSION', 0x80000034: 'DYLD_EXPORTS_TRIE', 0x80000033: 'DYLD_CHAINED_FIXUPS',
      0x22: 'DYLD_INFO', 0x80000022: 'DYLD_INFO_ONLY', 0x1d: 'CODE_SIGNATURE', 0x2b: 'DYLIB_CODE_SIGN_DRS',
      0x80000018: 'LOAD_WEAK_DYLIB', 0x10: 'PREBOUND_DYLIB', 0x8000001f: 'REEXPORT_DYLIB',
      0x2c: 'ENCRYPTION_INFO_64', 0x2e: 'LINKER_OPTIMIZATION_HINT'}

def check_slice(d, off, name, errs, out):
    if len(d) < off + 32:
        errs.append('%s: короче заголовка' % name); return
    magic, cpu, sub, ft, ncmds, szcmds, flags, _ = struct.unpack_from('<IiiIIIII', d, off)
    if magic != 0xfeedfacf:
        errs.append('%s: магия %#x, ожидается 0xfeedfacf (64-бит little-endian)' % (name, magic)); return
    cpus = CPU.get(cpu & 0xffffffff, 'неизвестный %#x' % cpu)
    fts = FT.get(ft, 'неизвестный %d' % ft)
    out.append('%s: Mach-O 64, cpu %s, тип %s, команд %d (%d байт), флаги %#x' % (name, cpus, fts, ncmds, szcmds, flags))
    if cpus not in ('x86_64', 'arm64'): errs.append('%s: cputype %s' % (name, cpus))
    if ft not in FT: errs.append('%s: filetype %d' % (name, ft))
    if off + 32 + szcmds > len(d): errs.append('%s: команды выходят за файл' % name); return
    p = off + 32; segs = []; dylibs = []; entry = None; fileend = len(d) - off
    for i in range(ncmds):
        if p + 8 > off + 32 + szcmds: errs.append('%s: команда %d за sizeofcmds' % (name, i)); break
        cmd, sz = struct.unpack_from('<II', d, p)
        if sz < 8 or sz % 8 or p + sz > off + 32 + szcmds: errs.append('%s: команда %d: размер %d' % (name, i, sz)); break
        nm = LC.get(cmd, '%#x' % cmd)
        if cmd == 0x19:
            sn = d[p+8:p+24].split(b'\0')[0].decode('latin1')
            vmaddr, vmsize, fo, fsz = struct.unpack_from('<QQQQ', d, p + 24)
            segs.append(sn)
            out.append('  сегмент %-12s vm %#x+%#x файл %#x+%#x' % (sn, vmaddr, vmsize, fo, fsz))
            if fo + fsz > fileend: errs.append('%s: сегмент %s выходит за файл' % (name, sn))
        elif cmd in (0xc, 0x8000018, 0x8000001f, 0xd):
            nameoff, = struct.unpack_from('<I', d, p + 8)
            dn = d[p+nameoff:p+sz].split(b'\0')[0].decode('latin1')
            if cmd != 0xd: dylibs.append(dn)
            out.append('  %s %s' % (nm, dn))
        elif cmd == 0x80000028:
            entry = 'MAIN +%#x' % struct.unpack_from('<Q', d, p + 8)[0]; out.append('  ' + entry)
        elif cmd == 0x5:
            entry = 'UNIXTHREAD'; out.append('  UNIXTHREAD')
        else:
            out.append('  ' + nm)
        p += sz
    if ft == 2:
        for s in ('__PAGEZERO', '__TEXT', '__LINKEDIT'):
            if s not in segs: errs.append('%s: нет сегмента %s' % (name, s))
        if entry is None: errs.append('%s: нет точки входа (LC_MAIN/LC_UNIXTHREAD)' % name)
    if ft in (2, 6):
        if not any(x == '/usr/lib/libSystem.B.dylib' for x in dylibs):
            errs.append('%s: нет LC_LOAD_DYLIB /usr/lib/libSystem.B.dylib' % name)

def check(path):
    errs = []; out = []
    d = open(path, 'rb').read()
    if len(d) < 4: return ['%s: пустой файл' % path], out
    if d[:4] in (b'\xca\xfe\xba\xbe',):
        n, = struct.unpack_from('>I', d, 4)
        out.append('%s: fat, срезов %d' % (path, n))
        for i in range(n):
            cpu, sub, off, size, al = struct.unpack_from('>iiIII', d, 8 + 20 * i)
            check_slice(d[:off + size], off, '%s[%s]' % (path, CPU.get(cpu & 0xffffffff, hex(cpu))), errs, out)
    else:
        check_slice(d, 0, path, errs, out)
    return errs, out

def sample():
    # Минимальный x86_64 EXECUTE: PAGEZERO, TEXT, LINKEDIT, MAIN, LOAD_DYLIB libSystem.
    def seg(n, vm, vs, fo, fs):
        return struct.pack('<II16sQQQQiiII', 0x19, 72, n, vm, vs, fo, fs, 7, 5, 0, 0)
    dl = b'/usr/lib/libSystem.B.dylib\0'
    dl += b'\0' * (-(24 + len(dl)) % 8)
    cmds = seg(b'__PAGEZERO', 0, 0x100000000, 0, 0) + seg(b'__TEXT', 0x100000000, 0x1000, 0, 0x1000)
    cmds += seg(b'__LINKEDIT', 0x100001000, 0x1000, 0x1000, 0x100)
    cmds += struct.pack('<IIQQ', 0x80000028, 24, 0x1000, 0)
    cmds += struct.pack('<IIIIII', 0xc, 24 + len(dl), 24, 2, 0x10000, 0x10000) + dl
    hdr = struct.pack('<IiiIIIII', 0xfeedfacf, 0x01000007, 3, 2, 5, len(cmds), 0x200085, 0)
    return hdr + cmds + b'\0' * (0x1100 - 32 - len(cmds))

mode = sys.argv[1]; files = sys.argv[2:]
bad = 0
if mode == 'selftest':
    import tempfile
    with tempfile.TemporaryDirectory() as t:
        good = os.path.join(t, 'sample.macho'); open(good, 'wb').write(sample())
        e, o = check(good)
        print('\n'.join(o))
        if e: print('selftest: образец отклонён:', e); sys.exit(1)
        # порчи: образец без libSystem, с чужой магией, с обрезанным концом — обязаны быть отклонены
        s = sample()
        for nm, b in (('без libSystem', s.replace(b'libSystem', b'libFoo\0\0\0')), ('магия', b'\x7fELF' + s[4:]),
                      ('обрезан', s[:0x600]), ('ncmds', s[:16] + struct.pack('<I', 9) + s[20:])):
            f = os.path.join(t, 'bad'); open(f, 'wb').write(b)
            e, _ = check(f)
            if not e: print('selftest: порча «%s» не поймана' % nm); sys.exit(1)
    print('selftest: образец принят, 4 порчи пойманы')
for f in files:
    e, o = check(f)
    print('\n'.join(o))
    for x in e: print('ОШИБКА', x, file=sys.stderr)
    bad += bool(e)
sys.exit(1 if bad else 0)
PYEOF
)
tool() { # внешний разбор для сверки, если есть
	f="$1"
	if command -v llvm-objdump >/dev/null 2>&1; then echo "--- llvm-objdump"; llvm-objdump --macho --private-headers "$f" 2>&1 | head -60
	elif command -v otool >/dev/null 2>&1; then echo "--- otool"; otool -hlL "$f" 2>&1 | head -60; fi
}
if [ "$1" = --selftest ]; then
	shift
	python3 -I -c "$PY" selftest "$@" || exit 1
	for f in "$@"; do tool "$f"; done
	exit 0
fi
python3 -I -c "$PY" check "$@" || exit 1
for f in "$@"; do tool "$f"; done
