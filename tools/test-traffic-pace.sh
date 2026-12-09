#!/bin/sh
# Ход времени консольного окна Gl3dTraffic (Run, Listen): x1 — 10 с реального дают 10 +- 0,5 с модельного, x10 — 100 +- 5 с; часы HUD —
# модельное время. Окно без экрана (SDL_VIDEODRIVER=offscreen). Ядро active.
#   tools/test-traffic-pace.sh
set -e
BB="$(cd "$(dirname "$0")/.." && pwd)"
export BB_KERNEL="${BB_KERNEL:-active}"
. "$BB/tools/env.sh"
"$BB/tools/go64.sh" Gl3dSdl Gl3dGl Gl3dGlRaw Gl3dGlx Gl3dShader Gl3dGlf Gl3dMem Gl3dWin Gl3dCity0 ObxSun ObxTrafficMap ObxTrafficBus ObxTraffic ObxTrafficPed ObxTrafficBld ObxTrafficDem ObxTrafficLc Gl3dSky Gl3dAudioSynth Gl3dAudio Gl3dTraffic >/dev/null 2>&1 || { echo "test-traffic-pace: компиляция не удалась" >&2; exit 2; }
out=$(echo Gl3dTraffic.Pace | SDL_VIDEODRIVER=offscreen timeout 120 "$BB/tools/run64.sh" 2>&1 | grep "^Pace") || { echo "test-traffic-pace: нет вывода Pace" >&2; exit 1; }
echo "$out"
m1=$(echo "$out" | sed -n 's/^Pace x *1 model_ms *\([0-9]*\).*/\1/p')
m10=$(echo "$out" | sed -n 's/^Pace x *10 model_ms *\([0-9]*\).*/\1/p')
[ -n "$m1" ] && [ "$m1" -ge 9500 ] && [ "$m1" -le 10500 ] || { echo "test-traffic-pace: x1 дал ${m1:-?} мс модельного за 10 с" >&2; exit 1; }
[ -n "$m10" ] && [ "$m10" -ge 95000 ] && [ "$m10" -le 105000 ] || { echo "test-traffic-pace: x10 дал ${m10:-?} мс модельного за 10 с" >&2; exit 1; }
echo "test-traffic-pace: ok (x1 ${m1} мс, x10 ${m10} мс за 10 с)"
