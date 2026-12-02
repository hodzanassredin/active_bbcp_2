#!/bin/sh
# Установка сторонних пакетов Paket «Ogl» и «Sdl2» (привязки OpenGL и SDL2) в рабочую копию.
#
#   tools/paket-sdl.sh            # скачать, раскодировать, поправить под Linux amd64, скомпилировать
#   tools/paket-sdl.sh --no-fetch # без скачивания (файлы уже в .work/paket-dl)
#
# Что делает:
#  1. качает http://stdcoded.oberon.org/bbext/{ogl,sdl2}.txt в .work/paket-dl (код сторонний, не исполняется
#     нигде, кроме компилятора BlackBox; в git он не попадает — /Ogl/ и /Sdl2/ в .gitignore, лицензия — docs/sdl-probe.md);
#  2. раскодирует StdCoder-формат без GUI модулем PaketDecode (Paket/Mod/Decode.cp) — файлы пакета ложатся по путям,
#     записанным в пакете, в каталог установки; .odc с переключателями DevSelectors (os:lin/os:win) переводятся в
#     текст .cp с выбором «lin» и кладутся в <корень>/Ogl/Mod и <корень>/Sdl2/Mod — оттуда читает компилятор;
#  3. правит для amd64 (python3, правила в самом скрипте): `Out`→`Log` в Ogl Lib; у процедур OpenGL32/GLU32 флаг
#     [ccall] (без него аргументы идут не по SysV); `Address = INTEGER` → LONGINT (указатели 64-битные);
#  4. компилирует dev0Linux порядком из Docu/Compile-List пакетов (ветка Linux) и пробу Gl3d/Mod/Probe.cp.
# Нужны libSDL2-2.0.so.0 и libGL.so.1 (apt: libsdl2-2.0-0, libgl1) — скрипт их не ставит.
set -e
BB="$(cd "$(dirname "$0")/.." && pwd)"
INSTALL="${BB64INSTALL:-$BB/.work/BB64LIN}"
DL="$BB/.work/paket-dl"
BASE=http://stdcoded.oberon.org/bbext
[ -x "$INSTALL/blackbox-console" ] || { echo "paket-sdl: нет мира в $INSTALL — tools/build64.sh" >&2; exit 2; }

mkdir -p "$DL"
if [ "${1:-}" != --no-fetch ]; then
	for p in ogl sdl2; do curl -fsS -m 60 -o "$DL/$p.txt" "$BASE/$p.txt"; done
fi

# 2. раскодирование
"$BB/tools/go64.sh" PaketDecode >/dev/null
mkdir -p "$INSTALL/Pdl"; cp "$DL/ogl.txt" "$DL/sdl2.txt" "$INSTALL/Pdl/"
(
	echo 'PaketDecode.File("Pdl", "ogl.txt")'
	echo 'PaketDecode.File("Pdl", "sdl2.txt")'
	for d in Ogl/Mod Sdl2/Mod; do echo "PaketDecode.ToUtf8(\"$d\", \"os\", \"lin\")"; done
) | "$BB/tools/iso.sh" "$BB/tools/run64.sh"
for s in Ogl Sdl2; do
	rm -rf "$BB/$s"; mkdir -p "$BB/$s/Mod"
	for f in "$INSTALL/$s/Mod"/*.utf8; do mv "$f" "$BB/$s/Mod/$(basename "$f" .utf8).cp"; done
	[ -d "$INSTALL/$s/Rsrc" ] && cp -r "$INSTALL/$s/Rsrc" "$BB/$s/Rsrc"
	rm -f "$INSTALL/$s/Mod"/*.odc
done
rm -rf "$INSTALL/Pdl"

# 3. правки под amd64
python3 -I - "$BB" <<'PY'
import re, sys
bb = sys.argv[1]
def patch(path, fn):
    s = open(path, encoding='utf-8', newline='').read()
    t = fn(s)
    assert t != s, path
    open(path, 'w', encoding='utf-8', newline='').write(t)
patch(bb + '/Ogl/Mod/Lib.cp', lambda s: s.replace('GLU32, Out;', 'GLU32, Log;').replace('Out.String', 'Log.String').replace('Out.Ln', 'Log.Ln'))
for m in ('OpenGL32', 'GLU32'):
    def f(s):
        s = re.sub(r'(?m)^PROCEDURE(\s+)(\w+\*)(\s*)\[', r'PROCEDURE [ccall]\1\2\3[', s)
        s = re.sub(r'ADR(\s*): INTEGER', r'ADR\1: LONGINT', s)
        return s.replace('Address* = INTEGER;', 'Address* = LONGINT;')
    patch(bb + '/Ogl/Mod/' + m + '.cp', f)
PY

# 4. компиляция
CMD="$BB/.work/paket-sdl.cmd"
cat > "$CMD" <<EOT
DevCompiler64.InitLogMarks
DevLibrarian.EnableDevLib('$INSTALL', 'Mod64')
DevCompiler64.CompileThis OglOpenGL32 OglGLU32 OglLib
DevCompiler64.CompileThis Sdl2Utf Sdl2Timer Sdl2OglTools Sdl2Const Sdl2CTypes Sdl2Lib Sdl2Video Sdl2Events Sdl2Lin Sdl2StdLin
DevCompiler64.CompileThis Gl3dFlt Gl3dSdl Gl3dProbe
DevLibrarian.DisableDevLib
EOT
out=$("$BB/tools/iso.sh" sh -c "cd '$BB' && ./dev0Linux < '$CMD'" 2>&1)
printf '%s\n' "$out" | grep -E '^compiling|error|not found'
if printf '%s\n' "$out" | grep -qE 'error|not found'; then echo "paket-sdl: ошибка компиляции" >&2; exit 1; fi
echo "paket-sdl: готово. Запуск: echo Gl3dProbe.Run | DISPLAY=:0 tools/run64.sh"
