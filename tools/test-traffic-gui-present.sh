#!/bin/sh
# Кадры окна Gl3dTrafficGui в GUI-процессе BlackBox доходят до экрана (ADR 0156): GTK4 в том же процессе рисует окно BlackBox своим
# контекстом EGL на той же нити, и без Gl3dWin.Bind/Release кадры уходили не в окно — на экране оставался первый кадр (КАДР/С 0),
# хотя счёт кадров шёл. Дисплей — Xephyr :6; два снимка окна (xwd) с паузой 4 с обязаны различаться (HUD: КАДР/С, машины).
# SKIP без Xephyr, xwd, xwininfo или DISPLAY родителя.
#   tools/test-traffic-gui-present.sh
BB="$(cd "$(dirname "$0")/.." && pwd)"
export BB_KERNEL="${BB_KERNEL:-active}"
. "$BB/tools/env.sh"
for c in Xephyr xwd xwininfo; do command -v $c >/dev/null 2>&1 || { echo "SKIP traffic-gui-present: нет $c"; exit 0; }; done
[ -n "${DISPLAY:-}" ] || { echo "SKIP traffic-gui-present: нет DISPLAY родителя для Xephyr"; exit 0; }
"$BB/tools/go64.sh" ActorV LinPace LinInit Gl3dSdl Gl3dGl Gl3dGlRaw Gl3dGlx Gl3dShader Gl3dGlf Gl3dMem Gl3dWin Gl3dCity0 ObxSun ActorVGrain ActorVRemind ActorVWindow ObxCityMap ObxCity ObxTrafficMap ObxTrafficBus ObxTraffic ObxTrafficPed ObxTrafficBld ObxTrafficDem ObxTrafficLc ObxTrafficCity Gl3dSky Gl3dAudioSynth Gl3dAudio Gl3dTraffic Gl3dTrafficGui >/dev/null 2>&1 || { echo "traffic-gui-present: компиляция не удалась" >&2; exit 1; }
D=:6
work=$(mktemp -d)
Xephyr -br -ac -noreset -screen 1280x720 $D >/dev/null 2>&1 &
xpid=$!
bpid=""
trap 'kill -9 $bpid 2>/dev/null; kill $xpid 2>/dev/null; rm -rf "$work"' EXIT INT TERM
sleep 2
( cd "$INSTALL" && exec env DISPLAY=$D GDK_BACKEND=x11 SDL_AUDIODRIVER=dummy LD_LIBRARY_PATH="$INSTALL" ./blackbox --BB_RUN=Gl3dTrafficGui.Run --CARS=${CARS:-2000} --THREADS=${THREADS:-0} --DIAG=1 ) >"$work/out" 2>&1 &
bpid=$!
i=0; win=""
while [ $i -lt 120 ] && [ -z "$win" ]; do
	sleep 0.5; i=$((i + 1))
	win=$(DISPLAY=$D xwininfo -root -tree 2>/dev/null | grep '"Gl3dTraffic (GUI)"' | awk '{print $1}')
done
[ -n "$win" ] || { tail -5 "$work/out" >&2; echo "traffic-gui-present: окна нет" >&2; exit 1; }
# окно SDL — поверх окна BlackBox (без менеджера окон Xephyr не поднимает его сам)
python3 -I -c "
import ctypes,sys
x=ctypes.CDLL('libX11.so.6'); x.XOpenDisplay.restype=ctypes.c_void_p
d=ctypes.c_void_p(x.XOpenDisplay(b'$D')); x.XRaiseWindow(d,ctypes.c_ulong(int('$win',16))); x.XSync(d,0)"
i=0
while [ $i -lt 120 ] && [ "$(grep -c 'diag, опросов' "$work/out")" -lt 4 ]; do sleep 0.5; i=$((i + 1)); done
DISPLAY=$D xwd -id "$win" -silent >"$work/a.xwd"
sleep 4
DISPLAY=$D xwd -id "$win" -silent >"$work/b.xwd"
grep 'diag, опросов' "$work/out" | tail -1
if cmp -s "$work/a.xwd" "$work/b.xwd"; then
	echo "FAIL traffic-gui-present: окно не меняется 4 с, хотя кадры считаются (кадр не доходит до экрана)"; exit 1
fi
grep -q 'diag, опросов .*кадров [1-9]' "$work/out" || { echo "FAIL traffic-gui-present: кадров нет"; exit 1; }
echo "traffic-gui-present: ok"
