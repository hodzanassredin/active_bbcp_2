#!/usr/bin/env python3
"""Сверка констант GL_* в Gl3d/Mod/{Gl,Glx}.cp с заголовками Khronos системы (GL/gl.h, glext.h, glcorearb.h).

    python3 tools/gl3d-check-consts.py [каталог заголовков, по умолчанию /usr/include/GL]

Заголовки только читаются (значения — факты спецификации, текст в репозиторий не попадает). Код выхода 1 — есть расхождение
или константа, которой нет ни в одном заголовке. Константы SDL здесь не проверяются (заголовков SDL2 в системе нет)."""
import re, sys, os

inc = sys.argv[1] if len(sys.argv) > 1 else '/usr/include/GL'
ref = {}
for h in ('gl.h', 'glext.h', 'glcorearb.h'):
    p = os.path.join(inc, h)
    if not os.path.exists(p):
        continue
    for m in re.finditer(r'^\s*#\s*define\s+(GL_\w+)\s+(0x[0-9A-Fa-f]+|\d+)\b', open(p, errors='replace').read(), re.M):
        ref.setdefault(m.group(1), int(m.group(2), 0))
if not ref:
    sys.exit('нет заголовков в ' + inc)

here = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'Gl3d', 'Mod')
bad = n = 0
for f in ('Gl.cp', 'Glx.cp'):
    text = open(os.path.join(here, f), encoding='utf-8').read()
    text = re.sub(r'\(\*.*?\*\)', '', text, flags=re.S)
    for m in re.finditer(r'\b(GL_\w+)\*\s*=\s*([0-9][0-9A-F]*H?)\s*;', text):
        name, lit = m.group(1), m.group(2)
        val = int(lit[:-1], 16) if lit.endswith('H') else int(lit)
        n += 1
        if name not in ref:
            print('НЕТ В ЗАГОЛОВКАХ', f, name, hex(val)); bad += 1
        elif ref[name] != val:
            print('РАСХОЖДЕНИЕ', f, name, 'у нас', hex(val), 'в заголовке', hex(ref[name])); bad += 1
print('gl3d-check-consts: проверено %d, расхождений %d' % (n, bad))
sys.exit(1 if bad else 0)
