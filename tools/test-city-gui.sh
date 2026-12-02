#!/bin/sh
# Окно «Город и эпидемия» ObxCityView в живом BlackBox без экрана пользователя.
#
#   tools/test-city-gui.sh           # синтетический город 8 x 8
#   tools/test-city-gui.sh --map     # режим «карта» (Калуга по Obx/Rsrc/City/kaluga.cmap; дольше: ~30 с на построение)
#
# BlackBox идёт на gtk4-broadwayd; команда Obx_devCityGui.Run (хук
# --BB_RUN) запускает ObxCityView.Start, ждёт, пока окно нарисует кадры и мир
# пройдёт двое суток, закрывает школы командой ObxCityView.CloseSchools и
# проверяет, что за ещё трое суток в школы никто не пришёл. Успех — строка
# «ObxCityGui: ok=1». Всё идёт в своём сетевом пространстве (unshare -rmn); мышь не эмулируется, DISPLAY
# пользователя не используется. Нет gtk4-broadwayd — SKIP.
# Порог кадров/с (ADR 0069) проверяет модуль теста; PACE_MUT=1 ставит порчу «таймер GLib не ставится на срок»
# (LinPace): проверка обязана покраснеть.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

TMO=120; RUN=Obx_devCityGui.Run

skip() { echo "SKIP ObxCity gui: $*"; exit 0; }

if [ "${1:-}" = --inner ]; then
	work=$2; BROADWAYD=$3; RUN=${4:-Obx_devCityGui.Run}; [ "$RUN" = Obx_devCityGui.Run ] || TMO=300
	ip link set lo up || exit 2
	rt="$work/runtime"
	d=100
	socket="$rt/broadway$((d + 1)).socket"
	XDG_RUNTIME_DIR="$rt" "$BROADWAYD" -p $((d + 8080)) ":$d" >"$work/daemon.log" 2>&1 &
	dpid=$!
	i=0
	while [ ! -S "$socket" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
	if [ ! -S "$socket" ]; then
		echo "test-city-gui: gtk4-broadwayd не поднялся:" >&2
		cat "$work/daemon.log" >&2; kill "$dpid" 2>/dev/null; exit 1
	fi
	(
		cd "$INSTALL" &&
		env -u DISPLAY XDG_RUNTIME_DIR="$rt" GDK_BACKEND=broadway BROADWAY_DISPLAY=":$d" \
			LD_LIBRARY_PATH="$INSTALL" timeout -s KILL "$TMO" ./blackbox --BB_RUN="$RUN" --PACE_MUT="${PACE_MUT:-0}"
	) >"$work/out" 2>&1
	rc=$?
	kill "$dpid" 2>/dev/null
	exit $rc
fi

if [ "${1:-}" = --map ]; then RUN=Obx_devCityGui.RunMap; TMO=300; fi
BROADWAYD="$BB/.work/gtk4-bin/usr/bin/gtk4-broadwayd"
if [ ! -x "$BROADWAYD" ]; then
	BROADWAYD=$(command -v gtk4-broadwayd 2>/dev/null || true)
fi
[ -n "$BROADWAYD" ] || skip "нет gtk4-broadwayd (пакет libgtk-4-bin)"
[ -x "$INSTALL/blackbox" ] || { echo "test-city-gui: нет $INSTALL/blackbox — соберите tools/build64.sh" >&2; exit 2; }
probe=$(unshare -rmn true 2>&1) || skip "unshare -rmn недоступен: $probe"

work=$(mktemp -d "${TMPDIR:-/tmp}/bbcitygui.XXXXXX") || exit 1
mkdir -m 700 "$work/runtime" || { rm -rf "$work"; exit 1; }
trap 'rm -rf "$work"' EXIT INT TERM

pass=0
while [ $pass -lt 3 ]; do
	pass=$((pass + 1))
	if "$BB/tools/go64.sh" LinPace LinInit ActorV ActorVGrain ActorVRemind ActorVWindow ObxCityMap ObxCity ObxCityView Obx_devCityGui >"$work/compile.log" 2>&1; then break; fi
	if [ $pass -eq 3 ]; then
		echo "test-city-gui: компиляция не удалась:" >&2
		tail -40 "$work/compile.log" >&2; exit 1
	fi
done

unshare -rmn sh "$0" --inner "$work" "$BROADWAYD" "$RUN"
rc=$?
grep -E '^ObxCityGui:' "$work/out" | tail -10 || true
if [ $rc -ne 0 ] || ! grep -q 'ObxCityGui: ok=1' "$work/out"; then
	echo "test-city-gui: провал (код $rc)" >&2
	tail -40 "$work/out" >&2
	exit 1
fi
exit 0
