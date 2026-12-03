#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/LMSData.cp из тестовых примеров RFC 8554, приложение F (HSS, два уровня: случай 1 —
LMS_SHA256_M32_H5 с LMOTS_SHA256_N32_W8, случай 2 — H10 с W4): python3 make-lms.py rfc8554.txt > LMSData.cp.
Разбор текста RFC: строки «имя значение» и продолжения; колонтитулы страниц пропускаются."""
import re, sys
def parse(path):
    out, cur = {}, None
    for ln in open(path).read().split('\n'):
        m = re.match(r'\s+Test Case (\d) (Public Key|Message|Signature)\s*$', ln)
        if m: cur = (m.group(1), m.group(2)); out[cur] = ''; continue
        if re.match(r'^(McGrew|RFC 8554)', ln) or cur is None: continue
        if re.match(r'^\s+Test Case (\d) Private Key', ln): cur = None; continue
        if cur[1] == 'Message':
            m2 = re.match(r'^\s+(?:Message\s+)?((?:[0-9a-f]{2})+)\s+\|', ln)
            if m2: out[cur] += m2.group(1)
        else:
            if ln.strip().startswith(('levels', 'Nspk')): out[cur] += ln.split()[1]; continue
            m2 = re.match(r'^   (?:[A-Za-z0-9\[\]: ]+?\s{2,})?((?:[0-9a-f]{8,})+)(?:\s+#.*)?$', ln)
            if m2: out[cur] += m2.group(1)
    return out
v = parse(sys.argv[1])
lines = []
for c in '12':
    for key, nm in (('Public Key', 'pub'), ('Message', 'msg'), ('Signature', 'sig')):
        h = v[(c, key)].upper(); parts = [h[i:i + 56] for i in range(0, len(h), 56)]
        lines.append('\t\tT%s_%s* = ' % (c, nm) + ' +\n\t\t'.join('"%s"' % p for p in parts) + ';')
print('MODULE Crypto_devLMSData;')
print('(** Тестовые примеры RFC 8554, приложение F: HSS из двух уровней LMS_SHA256_M32 (H5 + W8 и H10 + W4).\n\n\tСгенерировано Crypto_dev/Vectors/make-lms.py из текста RFC 8554. *)\n')
print('\tCONST'); print('\n'.join(lines)); print('END Crypto_devLMSData.')
