#!/bin/sh
# Замер 60 кадров/с демо «Машины-акторы на дорогах» (Gl3dTrafficGui) в GUI-версии blackbox: главный цикл GTK4 на Broadway, окно SDL/OpenGL — на
# X-дисплее пользователя ($DISPLAY, по умолчанию :0), всё на одной (главной) нити процесса.
#
#   tools/test-traffic3d.sh [Fast60|FastPace|FastResidents|FastTransit]
#
# Команда --BB_RUN исполняется на главной нити внутри окна BlackBox и заводит действие-кадр (Services.DoLater); итог — строка
# «Gl3dTrafficGui: … кадр/с …» в выводе. Подробности — docs/traffic.md, ADR 0071. SKIP без gtk4-broadwayd.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

MOD=Gl3dTrafficGui
TMO=120
CMD="${1:-Fast60}"

skip() {
	echo "SKIP $MOD: $*"
	exit 0
}

BROADWAYD="$BB/.work/gtk4-bin/usr/bin/gtk4-broadwayd"
if [ ! -x "$BROADWAYD" ]; then
	BROADWAYD=$(command -v gtk4-broadwayd 2>/dev/null || true)
fi
[ -n "$BROADWAYD" ] || skip "нет gtk4-broadwayd (пакет libgtk-4-bin); системный broadwayd — GTK3 и несовместим"
[ -x "$INTERP" ] || { echo "test-gui: нет $INTERP — соберите tools/build64.sh" >&2; exit 2; }
[ -x "$INSTALL/blackbox" ] || { echo "test-gui: нет $INSTALL/blackbox — соберите tools/build64.sh" >&2; exit 2; }

# Хук --BB_RUN живёт в LinInit; модули Gl3d компилируем в установку вместе с ним.
mods="ActorV LinPace LinInit Gl3dSdl Gl3dGl Gl3dGlRaw Gl3dGlx Gl3dShader Gl3dGlf Gl3dMem Gl3dWin Gl3dCity0 ObxSun ActorVGrain ActorVRemind ActorVWindow ObxCityMap ObxCity ObxTrafficMap ObxTrafficBus ObxTraffic ObxTrafficPed ObxTrafficBld ObxTrafficDem ObxTrafficLc ObxTrafficCity Gl3dSky Gl3dAudioSynth Gl3dAudio Gl3dTraffic Gl3dTrafficGui"
pass=0
while [ $pass -lt 3 ]; do
	pass=$((pass + 1))
	if "$BB/tools/go64.sh" $mods >"${TMPDIR:-/tmp}/gui-compile.log" 2>&1; then
		break
	fi
	if [ $pass -eq 3 ]; then
		echo "test-gui: компиляция не удалась (проход $pass):" >&2
		tail -40 "${TMPDIR:-/tmp}/gui-compile.log" >&2; exit 1
	fi
done

work=$(mktemp -d "${TMPDIR:-/tmp}/bbgui.XXXXXX") || exit 1
rt="$work/runtime"
mkdir -m 700 "$rt" || { rm -rf "$work"; exit 1; }
dpid=""
cleanup() {
	[ -n "$dpid" ] && kill "$dpid" 2>/dev/null
	rm -rf "$work"
}
trap cleanup EXIT INT TERM

# Broadway слушает http-порт 8080+display; берём свободный, чтобы не
# столкнуться с чужим/устаревшим демоном. Сокет дисплея — broadway<d+1>.
d=100
while [ $d -lt 1000 ]; do
	if ! ss -ltn 2>/dev/null | grep -q ":$((d + 8080)) "; then break; fi
	d=$((d + 1))
done
port=$((d + 8080))
socket="$rt/broadway$((d + 1)).socket"

XDG_RUNTIME_DIR="$rt" "$BROADWAYD" -p "$port" ":$d" >"$work/daemon.log" 2>&1 &
dpid=$!
i=0
while [ ! -S "$socket" ] && [ $i -lt 50 ]; do
	sleep 0.1; i=$((i + 1))
done
if [ ! -S "$socket" ]; then
	echo "test-gui: gtk4-broadwayd не поднялся:" >&2
	cat "$work/daemon.log" >&2; exit 1
fi

(
	cd "$INSTALL" &&
	env SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-offscreen}" XDG_RUNTIME_DIR="$rt" GDK_BACKEND=broadway BROADWAY_DISPLAY=":$d" \
		LD_LIBRARY_PATH="$INSTALL" timeout -s KILL "$TMO" ./blackbox --BB_RUN="Gl3dTrafficGui.$CMD" --PACE_MUT="${PACE_MUT:-0}" --CARS="${CARS:-5000}" --HALF="${HALF:-0}" --THREADS="${THREADS:-0}" --POP="${POP:-100}"
) >"$work/out" 2>&1
rc=$?

grep -E "^Gl3dTrafficGui:" "$work/out" || true
if [ $rc -ne 0 ] || ! grep -q "^Gl3dTrafficGui: .*кадр/с" "$work/out"; then
	echo "test-gui: $MOD — провал (код $rc)" >&2
	tail -30 "$work/out" >&2; exit 1
fi
# Порог (ADR 0069): с ограничителем 16 мс исполнитель ActorV держит около 60 кадров/с (до — 20). PACE_MUT=1 — порча
# «таймер GLib не ставится на срок»: порог обязан покраснеть.
if [ "$CMD" = Fast60 ]; then
	fps=$(sed -n 's/^Gl3dTrafficGui: .*кадр\/с \([0-9]*\)[,.]\([0-9]\).*/\1\2/p' "$work/out" | head -1)
	if [ -z "$fps" ] || [ "$fps" -lt 500 ]; then
		echo "test-gui: $MOD — кадров/с ниже порога 50 (${fps:-нет числа} десятых)" >&2; exit 1
	fi
fi
# Ход времени (x1): за 8 с реального модель проходит 8 +- 0,5 с, т.е. 4 шага мира в секунду (не 15 и не 60: шаг не на каждый кадр).
if [ "$CMD" = FastPace ]; then
	sps=$(sed -n 's/^Gl3dTrafficGui: .*шагов мира\/с \([0-9]*\)[,.]\([0-9]\).*/\1\2/p' "$work/out" | head -1)
	if [ -z "$sps" ] || [ "$sps" -lt 38 ] || [ "$sps" -gt 42 ]; then
		echo "test-gui: $MOD — ход x1: шагов мира/с ${sps:-нет числа} десятых, ждали 3,8 - 4,2" >&2; exit 1
	fi
fi
# Жители в окне (FastResidents; CARS=1500 HALF=400): граница часа идёт письмами дирижёра города, без вложенного ActorV.Run из обработчика
# кадра (TRAP 22). Старт 07:59:58, за 8 с проходит граница 8:00 и утренние поездки.
if [ "$CMD" = FastResidents ]; then
	grep -E "^Gl3dTrafficGui: Residents" "$work/out" || true
	h=$(sed -n 's/^Gl3dTrafficGui: Residents, часов \([0-9]*\), поездок заказано \([0-9]*\).*/\1 \2/p' "$work/out" | head -1)
	set -- $h
	if [ -z "$h" ] || [ "$1" -lt 8 ] || [ "$2" -lt 1 ]; then
		echo "test-gui: $MOD — жители: часов и поездок ${h:-нет строки Residents}, ждали часов не меньше 8 (7 до границы + граница 8:00) и поездок не меньше 1" >&2; exit 1
	fi
	if grep -q "TRAP" "$work/out"; then echo "test-gui: $MOD — ловушка в выводе" >&2; exit 1; fi
fi
# Жители, автобусы и пешеходы в окне (FastTransit; CARS=1500 HALF=400): к тем же условиям, что у FastResidents, добавлены автобусы по маршрутам OpenStreetMap
# (парк стоит на первых остановках, выезжает с первым шагом дня: после 06:00 уже на дорогах) и пешеходы жителей; без ловушек, автобусы останавливались.
if [ "$CMD" = FastTransit ]; then
	grep -E "^Gl3dTrafficGui: (Residents|Transit)" "$work/out" || true
	t=$(sed -n 's/^Gl3dTrafficGui: Transit, автобусов \([0-9]*\), остановок \([0-9]*\),.*/\1 \2/p' "$work/out" | head -1)
	set -- $t
	if [ -z "$t" ] || [ "$1" -lt 100 ] || [ "$2" -lt 1 ]; then
		echo "test-gui: $MOD — автобусы: число и остановки ${t:-нет строки Transit}, ждали автобусов не меньше 100 и остановок не меньше 1" >&2; exit 1
	fi
	h=$(sed -n 's/^Gl3dTrafficGui: Residents, часов \([0-9]*\), поездок заказано \([0-9]*\).*/\1 \2/p' "$work/out" | head -1)
	set -- $h
	if [ -z "$h" ] || [ "$1" -lt 8 ] || [ "$2" -lt 1 ]; then
		echo "test-gui: $MOD — жители: часов и поездок ${h:-нет строки Residents}" >&2; exit 1
	fi
	if grep -q "TRAP" "$work/out"; then echo "test-gui: $MOD — ловушка в выводе" >&2; exit 1; fi
fi
exit 0
