#!/bin/sh
# Окно Gl3dTrafficGui в GUI-процессе BlackBox на X11 (GTK4 в том же процессе держит свой GL-контекст): без подсказки SDL_VIDEO_X11_FORCE_EGL
# контекст SDL не становился текущим (BadAccess, «нет окна SDL/OpenGL»). Дисплей — Xephyr :8. SKIP без Xephyr или DISPLAY родителя.
#   tools/test-traffic-gui-x11.sh
BB="$(cd "$(dirname "$0")/.." && pwd)"
export BB_KERNEL="${BB_KERNEL:-active}"
. "$BB/tools/env.sh"
command -v Xephyr >/dev/null 2>&1 || { echo "SKIP traffic-gui-x11: нет Xephyr"; exit 0; }
[ -n "${DISPLAY:-}" ] || { echo "SKIP traffic-gui-x11: нет DISPLAY родителя для Xephyr"; exit 0; }
D=:8
Xephyr -br -ac -noreset -screen 1280x720 $D >/dev/null 2>&1 &
xpid=$!
trap 'kill $xpid 2>/dev/null' EXIT INT TERM
sleep 2
out=$(cd "$INSTALL" && env DISPLAY=$D GDK_BACKEND=x11 SDL_VIDEODRIVER=x11 LD_LIBRARY_PATH="$INSTALL" timeout -s KILL 90 ./blackbox --BB_RUN=Gl3dTrafficGui.FastPace --CARS=500 2>&1)
if echo "$out" | grep -q "нет окна SDL/OpenGL"; then
	echo "$out" | tail -5 >&2; echo "traffic-gui-x11: нет окна SDL/OpenGL (GL-контекст GTK4 мешает SDL)" >&2; exit 1
fi
echo "$out" | grep -q "^Gl3dTrafficGui: Fast60" || { echo "$out" | tail -5 >&2; echo "traffic-gui-x11: нет строки замера" >&2; exit 1; }
echo "traffic-gui-x11: ok"
