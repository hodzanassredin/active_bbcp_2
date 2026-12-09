#!/bin/sh
# Ввод в 3D-окне Gl3dTraffic: WASD по scancode (не зависит от раскладки), мышь захвачена только пока зажата правая кнопка,
# Esc не выходит, F10 выходит. События подставляет XTest в свой дисплей Xephyr (:5, окно на дисплее хозяина; сам дисплей
# хозяина не трогается); раскладка дисплея — ru,us (русская первой). SKIP без Xephyr, setxkbmap или DISPLAY родителя.
#
#   tools/test-traffic-input.sh
set -u
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
command -v Xephyr >/dev/null 2>&1 && command -v setxkbmap >/dev/null 2>&1 || { echo "SKIP traffic-input: нет Xephyr или setxkbmap"; exit 0; }
[ -n "${DISPLAY:-}" ] || { echo "SKIP traffic-input: нет DISPLAY родителя для Xephyr"; exit 0; }
[ -x "$INTERP" ] || { echo "test-traffic-input: нет $INTERP — tools/build64.sh" >&2; exit 2; }
D=:7
Xephyr -br -ac -noreset -screen 1280x720 $D >/dev/null 2>&1 &
xpid=$!
trap 'kill $xpid 2>/dev/null' EXIT INT TERM
sleep 2
DISPLAY=$D setxkbmap -layout ru,us
"$BB/tools/go64.sh" Gl3dSdl Gl3dGl Gl3dGlRaw Gl3dGlx Gl3dShader Gl3dGlf Gl3dMem Gl3dWin Gl3dCity0 ObxSun ObxTrafficMap ObxTrafficBus ObxTraffic ObxTrafficPed ObxTrafficBld ObxTrafficDem ObxTrafficLc Gl3dSky Gl3dAudioSynth Gl3dAudio Gl3dTraffic >/dev/null 2>&1 || { echo "test-traffic-input: компиляция не удалась" >&2; exit 1; }
out=$(mktemp)
( while ! grep -q "^Probe" "$out"; do sleep 0.3; done; sleep 3; python3 -I "$BB/tools/xtest-input.py" $D none ) &
ipid=$!
echo Gl3dTraffic.Probe | DISPLAY=$D timeout 90 "$BB/tools/run64.sh" > "$out" 2>&1 || true
wait $ipid
n=$(grep -c '^Probe' "$out")
y0=$(grep '^Probe' "$out" | head -1 | sed 's/.* y= *\([0-9-]*\) .*/\1/')
y1=$(grep '^Probe' "$out" | tail -1 | sed 's/.* y= *\([0-9-]*\) .*/\1/')
yaw=$(grep '^Probe' "$out" | tail -1 | sed 's/.* yaw= *\([0-9-]*\) .*/\1/')
held=$(grep -c 'right= 1' "$out")
fail=0
[ "$y1" -lt "$y0" ] || { echo "FAIL: W не сдвинул камеру (y $y0 -> $y1)"; fail=1; }
[ "$yaw" -ge 20 ] && [ "$yaw" -le 40 ] || { echo "FAIL: курс $yaw (ждали 20..40: поворот только с правой кнопкой)"; fail=1; }
[ "$held" -ge 1 ] || { echo "FAIL: захват мыши по правой кнопке не виден"; fail=1; }
[ "$n" -ge 13 ] && [ "$n" -lt 20 ] || { echo "FAIL: строк $n (ждали 13..19: Esc не выходит, F10 выходит)"; fail=1; }
tail -4 "$out"
[ $fail -eq 0 ] && echo "traffic-input: ok (раскладка ru,us; W, правая кнопка, Esc, F10)"
rm -f "$out"
exit $fail
