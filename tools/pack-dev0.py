#!/usr/bin/env python3
# Перепаковка загрузочного компилятора dev0Linux (формат DevPacker).
#
#   python3 -I tools/pack-dev0.py list <exe>
#   python3 -I tools/pack-dev0.py repack <старый exe> <новый exe> <Sub>=<каталог Code> ...
#
# dev0Linux — 32-битный ELF: в начале слинкованное ядро (Kernel, LinKernel,
# Files, LinFiles, LinPackedFiles, загрузчик), за ним приклеены файлы .ocf, в
# конце — таблица файлов и хвост из трёх целых: packTag, version, адрес таблицы
# (Dev/Mod/Packer.cp PackExe; читает Lin/Mod/PackedFiles.cp ReadResourceTable).
# Строки таблицы — UTF-16LE с нулём, целые — 4 байта LE.
#
# repack берёт ядро старого файла (байты до первого упакованного файла) и тот же
# список файлов в том же порядке; файл <Sub>/Code/<имя> заменяется файлом из
# указанного каталога, остальные переносятся из старого exe как есть. Дата у
# заменённых — 2000-01-01 00:00:00: результат зависит только от содержимого.
import os
import struct
import sys

PACK_TAG = 0x12681268
VERSION = 1
FIXED_DATE = (2000, 1, 1, 0, 0, 0)


def read_table(data):
    tag, ver, table = struct.unpack('<iii', data[-12:])
    if tag != PACK_TAG or ver != VERSION:
        sys.exit('pack-dev0: в файле нет таблицы упакованных файлов')
    pos = table
    count = struct.unpack('<i', data[pos:pos + 4])[0]
    pos += 4

    def read_str():
        nonlocal pos
        chars = []
        while True:
            (c,) = struct.unpack('<H', data[pos:pos + 2])
            pos += 2
            if c == 0:
                return ''.join(chars)
            chars.append(chr(c))

    entries = []
    for _ in range(count):
        path = read_str()
        name = read_str()
        adr, length, *date = struct.unpack('<8i', data[pos:pos + 32])
        pos += 32
        entries.append({'path': path, 'name': name, 'adr': adr, 'len': length, 'date': tuple(date)})
    if pos + 12 != len(data):
        sys.exit('pack-dev0: таблица не доходит до хвоста файла')
    return entries


def write_str(out, s):
    out += s.encode('utf-16-le') + b'\0\0'


def repack(old, new, repl):
    data = open(old, 'rb').read()
    entries = read_table(data)
    head = min(e['adr'] for e in entries)
    out = bytearray(data[:head])
    replaced = 0
    for e in entries:
        sub = e['path'].split('/')[0]
        src = os.path.join(repl[sub], e['name']) if sub in repl else None
        if src is not None:
            if not os.path.exists(src):
                sys.exit('pack-dev0: нет ' + src)
            body = open(src, 'rb').read()
            e['date'] = FIXED_DATE
            replaced += 1
        else:
            body = data[e['adr']:e['adr'] + e['len']]
        e['adr'] = len(out)
        e['len'] = len(body)
        out += body
    table = len(out)
    out += struct.pack('<i', len(entries))
    for e in entries:
        write_str(out, e['path'])
        write_str(out, e['name'])
        out += struct.pack('<8i', e['adr'], e['len'], *e['date'])
    out += struct.pack('<iii', PACK_TAG, VERSION, table)
    with open(new, 'wb') as f:
        f.write(out)
    os.chmod(new, 0o755)
    print('pack-dev0: ядро %d Б, файлов %d, заменено %d, итог %d Б' % (head, len(entries), replaced, len(out)))


def main():
    if len(sys.argv) == 3 and sys.argv[1] == 'list':
        for e in read_table(open(sys.argv[2], 'rb').read()):
            print('%s/%s %d %d' % (e['path'], e['name'], e['adr'], e['len']))
    elif len(sys.argv) >= 5 and sys.argv[1] == 'repack':
        repl = dict(a.split('=', 1) for a in sys.argv[4:])
        repack(sys.argv[2], sys.argv[3], repl)
    else:
        sys.exit(__doc__ if __doc__ else 'usage: list <exe> | repack <old> <new> <Sub>=<dir> ...')


if __name__ == '__main__':
    main()
