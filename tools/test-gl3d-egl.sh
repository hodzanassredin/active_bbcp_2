#!/bin/sh
# Свой EGL Gl3dWin (ADR 0136, п.53) на каждой карте машины: GL3D_PATH=egl, Gl3dTest.Info и Gl3dTest.HiDpi (масштаб из GDK_SCALE или
# Xft.dpi → поверхность в пикселях экрана), GL_RENDERER каждой карты — в выводе.
#
#   tools/test-gl3d-egl.sh     # нужен экран X11 ($DISPLAY); карта экрана, Mesa (если есть 50_mesa.json и /dev/dri) — иначе SKIP
#
# Карты: «экран» — как есть; «mesa» — __EGL_VENDOR_LIBRARY_FILENAMES=50_mesa.json с DRI_PRIME на каждое устройство
# /dev/dri/by-path/*-render; «nvidia-g0» — вторая NVIDIA (__NV_PRIME_RENDER_OFFLOAD_PROVIDER=NVIDIA-G0), если xrandr её знает.
set -u
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active
[ -n "${DISPLAY:-}" ] || { echo "SKIP Gl3d EGL: нет DISPLAY"; exit 0; }
ldconfig -p 2>/dev/null | grep -q 'libSDL2-2.0.so.0' || { echo "SKIP Gl3d EGL: нет libSDL2-2.0.so.0"; exit 0; }
ldconfig -p 2>/dev/null | grep -q 'libEGL.so.1' || { echo "SKIP Gl3d EGL: нет libEGL.so.1"; exit 0; }
[ -x "$INTERP" ] || { echo "test-gl3d-egl: нет $INTERP — tools/build64.sh" >&2; exit 2; }
"$BB/tools/go64.sh" Gl3dSdl Gl3dGl Gl3dGlRaw Gl3dGlx Gl3dShader Gl3dGlf Gl3dMem Gl3dWin Gl3dTest >/dev/null || { echo "test-gl3d-egl: компиляция не удалась" >&2; exit 1; }

fail=0
one() {	# one <метка> <команда> [переменные...]
	l=$1; c=$2; shift 2
	out=$(export GL3D_PATH=egl "$@"; echo "Gl3dTest.$c" | run64 2>&1)
	r=$(printf '%s\n' "$out" | sed -n 's/^GL_RENDERER //p' | head -1)
	if printf '%s\n' "$out" | grep -q '^Gl3dTest: ok'; then echo "ok   $l $c: $r $(printf '%s\n' "$out" | grep -o 'масштаб *[0-9]*' | head -1)"
	else echo "FAIL $l $c: $r" >&2; printf '%s\n' "$out" | tail -12 >&2; fail=1; fi
}
for c in Info HiDpi; do one экран $c; done
one "экран GDK_SCALE=1" HiDpi GDK_SCALE=1
one "экран GDK_SCALE=2" HiDpi GDK_SCALE=2
MESA=/usr/share/glvnd/egl_vendor.d/50_mesa.json
if [ -f "$MESA" ]; then
	for d in /dev/dri/by-path/*-render; do
		[ -e "$d" ] || continue
		p=$(basename "$d" -render | tr ':.' '__')
		# Mesa открывает только свои карты; NVIDIA через Mesa — отказ, это не провал
		out=$(export GL3D_PATH=egl __EGL_VENDOR_LIBRARY_FILENAMES=$MESA DRI_PRIME=$p; echo Gl3dTest.Info | run64 2>&1)
		printf '%s\n' "$out" | grep -q '^GL_RENDERER' || { echo "skip mesa $p: Mesa эту карту не открыла"; continue; }
		for c in Info HiDpi; do one "mesa $p" $c __EGL_VENDOR_LIBRARY_FILENAMES=$MESA DRI_PRIME=$p; done
	done
fi
if command -v xrandr >/dev/null 2>&1 && xrandr --listproviders 2>/dev/null | grep -q 'name:NVIDIA-G0'; then
	one nvidia-g0 Info __NV_PRIME_RENDER_OFFLOAD=1 __NV_PRIME_RENDER_OFFLOAD_PROVIDER=NVIDIA-G0
fi
exit $fail
