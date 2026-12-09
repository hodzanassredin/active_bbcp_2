#!/bin/sh
# Проверки подсистемы Gl3d (OpenGL/SDL2 из BlackBox amd64): константы, привязки, шейдеры/VBO, обход float, ноль выделений на кадре.
#
#   tools/test-gl3d.sh        # после tools/build64.sh; нужны DISPLAY, libSDL2-2.0.so.0, libGL.so.1 — иначе SKIP
#
# 1. tools/gl3d-check-consts.py — значения GL_* против заголовков Khronos системы;
# 2. Gl3dTest.Info   — контекст 3.3 core, загрузка расширений, шейдер, VBO, VAO, пиксель после DrawArrays;
# 3. Gl3dTest.Floats — SHORTREAL-функции через обход (Gl3dGlf): матрица и ClearColor;
# 4. Gl3dCity0.Bench — выделений из кучи за все кадры = 0.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active
[ -n "${DISPLAY:-}" ] || { echo "SKIP Gl3d: нет DISPLAY"; exit 0; }
ldconfig -p 2>/dev/null | grep -q 'libSDL2-2.0.so.0' || { echo "SKIP Gl3d: нет libSDL2-2.0.so.0 (apt: libsdl2-2.0-0)"; exit 0; }
ldconfig -p 2>/dev/null | grep -q 'libGL.so.1' || { echo "SKIP Gl3d: нет libGL.so.1 (apt: libgl1)"; exit 0; }
[ -x "$INTERP" ] || { echo "test-gl3d: нет $INTERP — tools/build64.sh" >&2; exit 2; }

python3 -I "$BB/tools/gl3d-check-consts.py" || exit 1
"$BB/tools/go64.sh" Gl3dSdl Gl3dGl Gl3dGlRaw Gl3dGlx Gl3dShader Gl3dGlf Gl3dMem Gl3dWin Gl3dTest Gl3dCity0 >/dev/null || { echo "test-gl3d: компиляция не удалась" >&2; exit 1; }

fail=0
for c in Gl3dTest.Info Gl3dTest.Floats; do
	out=$(echo "$c" | run64 2>&1)
	if printf '%s\n' "$out" | grep -q '^Gl3dTest: ok'; then echo "ok   $c"; else echo "FAIL $c" >&2; printf '%s\n' "$out" | tail -15 >&2; fail=1; fi
done
out=$(echo Gl3dCity0.Bench | run64 2>&1)
if printf '%s\n' "$out" | grep -q 'выделений за все кадры  *0,'; then echo "ok   Gl3dCity0.Bench: нет выделений на кадре"; else echo "FAIL Gl3dCity0.Bench" >&2; printf '%s\n' "$out" | tail -5 >&2; fail=1; fi
exit $fail
