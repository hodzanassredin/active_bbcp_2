#!/bin/sh
# GTK4-окна BlackBox на Wayland и на HiDPI без участия человека и без экрана пользователя.
#
#   tools/test-wayland.sh                 # масштабы 1 и 2: вложенный sway (headless) и Xephyr
#   SCALES="2" tools/test-wayland.sh      # только масштаб 2
#   SHOTS=<каталог> tools/test-wayland.sh # оставить кадры
#   WITH_3D=1 tools/test-wayland.sh       # ещё окно SDL/OpenGL (Gl3dTrafficGui) на Wayland, если Gl3d собран
#
# Для каждого масштаба S (пикселей экрана на пиксель интерфейса):
#   1. sway --headless с выходом 1280x800 и scale S, blackbox c GDK_BACKEND=wayland и командой
#      Lin_devWaylandProbe.Run: у каждого окна масштаб подложки порта равен S, начало окна известно
#      (на Wayland нет глобальных координат: LinGtk4Util.GetOrigin отдаёт позицию в одной
#      плоскости), поиск окна по точке порта (GetThisWindow, на нём стоит перетаскивание) находит окно;
#   2. то же на X11 в Xephyr с GDK_SCALE=S;
#   3. кадр экрана (grim / захват Xephyr): текст документа резкий (tools/wl-sharp.py), а не
#      растянутый из логического размера.
# Без sway и grim — SKIP (tools/wayland-tools.sh кладёт их в .work/wl-root без sudo), без Xephyr —
# X11-часть пропускается. Мышь здесь не эмулируется: перетаскивание проверено поиском окна по точке.
set -u
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

MOD=Lin_devWaylandProbe
SCALES="${SCALES:-1 2}"
ROOT="${WL_ROOT:-$BB/.work/wl-root}"
if ! command -v sway >/dev/null 2>&1 || ! command -v grim >/dev/null 2>&1; then
	if [ -x "$ROOT/usr/bin/sway" ]; then
		PATH="$ROOT/usr/bin:$PATH"; LD_LIBRARY_PATH="$ROOT/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
		export PATH LD_LIBRARY_PATH
	fi
fi
command -v sway >/dev/null 2>&1 && command -v grim >/dev/null 2>&1 || {
	echo "SKIP test-wayland: нет sway и grim (tools/wayland-tools.sh поставит их в .work/wl-root без sudo)"; exit 0; }
[ -x "$INSTALL/blackbox" ] || { echo "test-wayland: нет $INSTALL/blackbox — соберите tools/build64.sh" >&2; exit 2; }

pass=0
while [ $pass -lt 3 ]; do
	pass=$((pass + 1))
	"$BB/tools/go64.sh" LinInit $MOD >"${TMPDIR:-/tmp}/wayland-compile.log" 2>&1 && break
	if [ $pass -eq 3 ]; then
		echo "test-wayland: компиляция не удалась:" >&2; tail -30 "${TMPDIR:-/tmp}/wayland-compile.log" >&2; exit 1
	fi
done

work=$(mktemp -d "${TMPDIR:-/tmp}/bbwl.XXXXXX") || exit 1
shots="${SHOTS:-$work/shots}"; mkdir -p "$shots"
pids=""
cleanup() {
	for p in $pids; do kill -9 "$p" 2>/dev/null; done
	rm -rf "$work"
}
trap cleanup EXIT INT TERM
fail=0
bad() { echo "test-wayland: $*" >&2; fail=1; }

# check_probe <файл вывода> <масштаб> <метка>
check_probe() {
	out="$1"; s="$2"; tag="$3"
	grep '^WaylandProbe:' "$out"
	grep -q 'WaylandProbe: ok=1' "$out" || { bad "$tag: проба не дошла до конца"; tail -15 "$out" >&2; return; }
	n=$(grep -c '^WaylandProbe: window ' "$out")
	[ "$n" -ge 2 ] || bad "$tag: ожидалось не меньше двух окон, есть $n"
	[ "$(grep '^WaylandProbe: window ' "$out" | grep -vc " scale=$s ")" = 0 ] || bad "$tag: у окна масштаб подложки не $s"
	grep '^WaylandProbe: window ' "$out" | grep -q ' origin=ok' || bad "$tag: ни у одного окна не известно начало (GetOrigin)"
	grep -q 'WaylandProbe: hit=ok' "$out" || bad "$tag: окно по точке порта не найдено (GetThisWindow: так перетаскивание ищет окно под указателем)"
}

# check_sharp <масштаб> <метка> <кадры...>: каретка мигает — кадров несколько
check_sharp() {
	s="$1"; tag="$2"; shift 2
	python3 "$BB/tools/wl-sharp.py" "$s" "$@" || bad "$tag: текст документа размыт (подложка растянута из логического размера)"
}

for S in $SCALES; do
	# --- Wayland: sway headless
	rt="$work/rt$S"; mkdir -m 700 "$rt"
	printf 'output HEADLESS-1 mode 1280x800 scale %s\ndefault_border none\n' "$S" > "$work/sway$S.conf"
	XDG_RUNTIME_DIR="$rt" WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 \
		sway --unsupported-gpu -c "$work/sway$S.conf" >"$work/sway$S.log" 2>&1 &
	spid=$!; pids="$pids $spid"
	i=0; while [ ! -S "$rt/wayland-1" ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
	if [ ! -S "$rt/wayland-1" ]; then bad "sway не поднялся (масштаб $S)"; tail -5 "$work/sway$S.log" >&2; continue; fi
	run() { # run <файл вывода> <аргументы blackbox>
		o="$1"; shift
		( cd "$INSTALL" && env -u DISPLAY XDG_RUNTIME_DIR="$rt" WAYLAND_DISPLAY=wayland-1 GDK_BACKEND=wayland \
			LD_LIBRARY_PATH="$INSTALL${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" timeout -s KILL 60 ./blackbox "$@" ) >"$o" 2>&1
	}
	run "$work/wl$S.out" --BB_RUN="$MOD.Run"
	check_probe "$work/wl$S.out" "$S" "wayland x$S"
	( cd "$INSTALL" && exec env -u DISPLAY XDG_RUNTIME_DIR="$rt" WAYLAND_DISPLAY=wayland-1 GDK_BACKEND=wayland \
		LD_LIBRARY_PATH="$INSTALL${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" ./blackbox ) >"$work/wlgui$S.out" 2>&1 &
	gpid=$!; pids="$pids $gpid"
	sleep 6
	frames=""; k=0
	while [ $k -lt 5 ]; do
		XDG_RUNTIME_DIR="$rt" WAYLAND_DISPLAY=wayland-1 grim "$shots/wayland-x$S-$k.png" 2>/dev/null && frames="$frames $shots/wayland-x$S-$k.png"
		k=$((k + 1)); sleep 0.35
	done
	if [ -n "$frames" ]; then check_sharp "$S" "wayland x$S" $frames; else bad "wayland x$S: нет кадра"; fi
	kill -9 "$gpid" 2>/dev/null
	if [ "${WITH_3D:-0}" = 1 ]; then
		# окно SDL/OpenGL (Gl3dWin) на Wayland: SDL_VIDEODRIVER=wayland, GL-контекст через EGL. Модули Gl3d и города
		# собираются отдельно (список — tools/test-traffic3d.sh); долго и без GPU медленно, поэтому по запросу.
		# HUD масштабируется по Win.scale (Traffic.Hud); здесь проверяется размер поверхности и масштаб в строке замера.
		if [ -f "$INSTALL/Gl3d/Code/TrafficGui.ocf" ]; then
			# без флага поверхность GL в размере окна (масштаб 1); с --HIDPI=1 — в физических пикселях (масштаб S)
			for h in 0 1; do
				( cd "$INSTALL" && env -u DISPLAY XDG_RUNTIME_DIR="$rt" WAYLAND_DISPLAY=wayland-1 GDK_BACKEND=wayland SDL_VIDEODRIVER=wayland \
					LD_LIBRARY_PATH="$INSTALL${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" timeout -s KILL 120 \
					./blackbox --BB_RUN=Gl3dTrafficGui.FastPace --CARS=300 --HIDPI=$h ) >"$work/gl3d$S-$h.out" 2>&1
				want=1; [ "$h" = 1 ] && want=$S
				grep '^Gl3dTrafficGui: Fast60' "$work/gl3d$S-$h.out" | grep -q ", масштаб $want\$" \
					|| { tail -3 "$work/gl3d$S-$h.out" >&2; bad "wayland x$S: окно SDL/OpenGL с --HIDPI=$h: нет строки замера с масштабом $want"; }
				if [ "$h" = 1 ]; then
					python3 - "$work/gl3d$S-$h.out" "$S" <<'PY' || bad "wayland x$S: поверхность GL не в $S раза больше окна"
import re, sys
m = re.search(r"окно (\d+)x(\d+), поверхность (\d+)x(\d+)", open(sys.argv[1], encoding="utf-8", errors="replace").read())
s = int(sys.argv[2])
sys.exit(0 if m and int(m[3]) == s * int(m[1]) and int(m[4]) == s * int(m[2]) else 1)
PY
				fi
			done
		else
			echo "SKIP test-wayland: WITH_3D=1, но модули Gl3d не собраны (tools/test-traffic3d.sh компилирует их)"
		fi
	fi
	kill -9 "$spid" 2>/dev/null
done

# --- X11 в Xephyr с GDK_SCALE
if command -v Xephyr >/dev/null 2>&1 && [ -n "${DISPLAY:-}" ] && python3 -c 'import PIL.ImageGrab' 2>/dev/null; then
	n=20; while [ -e "/tmp/.X11-unix/X$n" ]; do n=$((n + 1)); done
	D=:$n
	Xephyr -br -ac -noreset -screen 1280x800 $D >/dev/null 2>&1 &
	xpid=$!; pids="$pids $xpid"; sleep 2
	for S in $SCALES; do
		( cd "$INSTALL" && env DISPLAY=$D GDK_BACKEND=x11 GDK_SCALE=$S LD_LIBRARY_PATH="$INSTALL${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
			timeout -s KILL 60 ./blackbox --BB_RUN="$MOD.Run" ) >"$work/x$S.out" 2>&1
		check_probe "$work/x$S.out" "$S" "x11 x$S"
		( cd "$INSTALL" && exec env DISPLAY=$D GDK_BACKEND=x11 GDK_SCALE=$S LD_LIBRARY_PATH="$INSTALL${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
			./blackbox ) >"$work/xgui$S.out" 2>&1 &
		gpid=$!; pids="$pids $gpid"; sleep 6
		frames=""; k=0
		while [ $k -lt 5 ]; do
			python3 -c "import sys; from PIL import ImageGrab; ImageGrab.grab(xdisplay='$D').save(sys.argv[1])" "$shots/x11-x$S-$k.png" \
				&& frames="$frames $shots/x11-x$S-$k.png"
			k=$((k + 1)); sleep 0.35
		done
		if [ -n "$frames" ]; then check_sharp "$S" "x11 x$S" $frames; else bad "x11 x$S: нет кадра"; fi
		kill -9 "$gpid" 2>/dev/null
	done
else
	echo "SKIP test-wayland: X11-часть (нет Xephyr, DISPLAY или PIL.ImageGrab)"
fi

[ $fail -eq 0 ] || { echo "test-wayland: провал" >&2; exit 1; }
echo "test-wayland: ok"
