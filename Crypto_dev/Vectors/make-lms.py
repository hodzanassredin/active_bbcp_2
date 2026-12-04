#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/LMSData.cp из тестовых примеров RFC 8554, приложение F (HSS, два уровня: случай 1 —
LMS_SHA256_M32_H5 с LMOTS_SHA256_N32_W8, случай 2 — H10 с W4):

    python3 make-lms.py [lms-rfc8554.txt] > ../Mod/LMSData.cp

Разбор текста RFC: строки «имя значение» и продолжения; колонтитулы страниц пропускаются. Кроме открытых ключей,
сообщений и подписей вынимается закрытый ключ примера 2 (I и SEED обоих уровней): по нему Crypto_devLMS проверяет
подпись — она должна совпасть с подписью RFC байт в байт."""
import os
import re
import sys

path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lms-rfc8554.txt')


def parse(path):
    out, cur = {}, None
    priv = {'top': {}, 'second': {}}
    level, pending = None, None
    for ln in open(path).read().split('\n'):
        m = re.match(r'\s+Test Case (\d) (Public Key|Message|Signature)\s*$', ln)
        if m:
            cur = (m.group(1), m.group(2))
            out[cur] = ''
            continue
        if re.match(r'^\s+Test Case 2 Private Key', ln):
            cur = None
            level, pending = 'top', None
            continue
        if re.match(r'^(McGrew|RFC 8554)', ln) or cur is None:
            if cur is None and level is not None:
                if 'Second level LMS tree' in ln:
                    level, pending = 'second', None
                    continue
                m2 = re.match(r'^\s+(SEED|I)\s+((?:[0-9a-f]{2})+)\s*$', ln)
                if m2:
                    pending = m2.group(1)
                    priv[level][pending] = m2.group(2)
                    continue
                m2 = re.match(r'^\s+((?:[0-9a-f]{2})+)\s*$', ln)
                if m2 and pending is not None:
                    priv[level][pending] += m2.group(1)
                    continue
                if ln.strip().startswith('----'):
                    continue
            continue
        if cur[1] == 'Message':
            m2 = re.match(r'^\s+(?:Message\s+)?((?:[0-9a-f]{2})+)\s+\|', ln)
            if m2:
                out[cur] += m2.group(1)
        else:
            if ln.strip().startswith(('levels', 'Nspk')):
                out[cur] += ln.split()[1]
                continue
            m2 = re.match(r'^   (?:[A-Za-z0-9\[\]: ]+?\s{2,})?((?:[0-9a-f]{8,})+)(?:\s+#.*)?$', ln)
            if m2:
                out[cur] += m2.group(1)
    return out, priv


v, priv = parse(path)


def const(name, h):
    h = h.upper()
    parts = [h[i:i + 56] for i in range(0, len(h), 56)] or ['']
    return '\t\t%s* = %s;' % (name, ' +\n\t\t'.join('"%s"' % p for p in parts))


lines = []
for c in '12':
    for key, nm in (('Public Key', 'pub'), ('Message', 'msg'), ('Signature', 'sig')):
        lines.append(const('T%s_%s' % (c, nm), v[(c, key)]))
for nm, key in (('T2_seed_top', ('top', 'SEED')), ('T2_I_top', ('top', 'I')),
                ('T2_seed_2', ('second', 'SEED')), ('T2_I_2', ('second', 'I'))):
    lines.append(const(nm, priv[key[0]][key[1]]))
print('MODULE Crypto_devLMSData;')
print('(** Тестовые примеры RFC 8554, приложение F: HSS из двух уровней LMS_SHA256_M32 (H5 + W8 и H10 + W4),\n'
      '\tзакрытый ключ примера 2 (I и SEED обоих уровней).\n\n'
      '\tСгенерировано Crypto_dev/Vectors/make-lms.py из текста RFC 8554 (lms-rfc8554.txt). *)\n')
print('\tCONST')
print('\n'.join(lines))
print('END Crypto_devLMSData.')
