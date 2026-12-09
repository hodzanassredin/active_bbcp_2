#!/usr/bin/env python3
"""Генерирует Crypto_dev/Mod/LMSMoreData.cp из тестовых примеров RFC 9858 (наборы SP 800-208), приложение A:
случай 1 — LMS_SHA256_M24_H5 + LMOTS_SHA256_N24_W8, 2 — LMS_SHAKE_M24_H5 + LMOTS_SHAKE_N24_W8,
3 — LMS_SHAKE_M32_H5 + LMOTS_SHAKE_N32_W8, 4 — LMS_SHA256_M24_H20 + LMOTS_SHA256_N24_W4:

    python3 make-lms9858.py [lms-rfc9858.txt] > ../Mod/LMSMoreData.cp

Значение элемента — первое слово строки из шестнадцатеричных цифр (не короче 8); подписи рисунков («Figure N:
Private Key / Public Key / Message / Signature») закрывают накопленное. Закрытый ключ — SEED (n байт) и I (16)."""
import os
import re
import sys

path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lms-rfc9858.txt')
text = open(path).read()
start = text.index('This appendix provides four test cases')
cases, acc, num = {}, '', None
for ln in text[start:].split('\n'):
    m = re.match(r'^A\.(\d)\.\s+Test (?:Case|Vector)', ln)
    if m:
        num, acc = m.group(1), ''
        continue
    m = re.match(r'^\s+Figure \d+: (Private Key|Public Key|Message|Signature)', ln)
    if m:
        cases.setdefault(num, {})[m.group(1)] = acc
        acc = ''
        continue
    if ln.startswith(('Fluhrer', 'RFC 9858')):
        continue
    for tok in ln.split():
        if tok.startswith(('#', '|')):
            break
        if re.fullmatch(r'(?:[0-9a-f]{2}){4,}', tok):
            acc += tok
            break
    if num == '4' and 'Signature' in cases.get('4', {}):
        break


def const(name, h):
    h = h.upper()
    parts = [h[i:i + 56] for i in range(0, len(h), 56)] or ['']
    return '\t\t%s* = %s;' % (name, ' +\n\t\t'.join('"%s"' % p for p in parts))


lines = []
for c in '1234':
    v = cases[c]
    priv = v['Private Key']
    lines.append(const('M%s_seed' % c, priv[:-32]))
    lines.append(const('M%s_I' % c, priv[-32:]))
    lines.append(const('M%s_pub' % c, v['Public Key']))
    lines.append(const('M%s_msg' % c, v['Message']))
    lines.append(const('M%s_sig' % c, v['Signature']))
print('MODULE Crypto_devLMSMoreData;')
print('(** Тестовые примеры RFC 9858, приложение A (наборы SP 800-208 с n = 24 и SHAKE256): одноуровневые HSS,\n'
      '\tзакрытый ключ (SEED, I), открытый ключ, сообщение, подпись.\n\n'
      '\tСгенерировано Crypto_dev/Vectors/make-lms9858.py из текста RFC 9858 (lms-rfc9858.txt). *)\n')
print('\tCONST')
print('\n'.join(lines))
print('END Crypto_devLMSMoreData.')
