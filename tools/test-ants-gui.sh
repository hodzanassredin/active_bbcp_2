#!/bin/sh
# Окно кластера муравьёв ObxAntsView в живом BlackBox без экрана пользователя.
#
#   tools/test-ants-gui.sh                 # 60 муравьёв, каждый — актор
#   tools/test-ants-gui.sh 100000 100      # 100 000 муравьёв в 100 стадах
#   tools/test-ants-gui.sh 1000000 100     # миллион
#
# BlackBox идёт на gtk4-broadwayd; команда Obx_devAntsGui.Run (хук --BB_RUN)
# вызывает команды страницы примера: Start, AddNode дважды, KillNode,
# RemoveNode, Stop — и ждёт, пока окно покажет результат каждой: число
# узлов, всех муравьёв и переезды стад; в строке шага — кадры в секунду
# и время кадра. Узлы — дочерние процессы
# blackbox-console. Успех — строка «ObxAntsGui: ok=1».
# Всё идёт в своём сетевом пространстве (unshare -rmn): порты 21000..21099
# заняты только внутри него. Мышь не эмулируется, DISPLAY пользователя не
# используется.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

TMO=240
ANTS=60; HERDS=60

skip() { echo "SKIP ObxAnts gui: $*"; exit 0; }

if [ "${1:-}" = --inner ]; then
	work=$2; BROADWAYD=$3; ANTS=$4; HERDS=$5
	ip link set lo up || exit 2
	rt="$work/runtime"
	d=100
	socket="$rt/broadway$((d + 1)).socket"
	XDG_RUNTIME_DIR="$rt" "$BROADWAYD" -p $((d + 8080)) ":$d" >"$work/daemon.log" 2>&1 &
	dpid=$!
	i=0
	while [ ! -S "$socket" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
	if [ ! -S "$socket" ]; then
		echo "test-ants-gui: gtk4-broadwayd не поднялся:" >&2
		cat "$work/daemon.log" >&2; kill "$dpid" 2>/dev/null; exit 1
	fi
	(
		cd "$INSTALL" &&
		env -u DISPLAY XDG_RUNTIME_DIR="$rt" GDK_BACKEND=broadway BROADWAY_DISPLAY=":$d" \
			LD_LIBRARY_PATH="$INSTALL" timeout -s KILL "$TMO" ./blackbox --BB_RUN="Obx_devAntsGui.Run" --STEP=150 --ANTS="$ANTS" --HERDS="$HERDS"
	) >"$work/out" 2>&1
	rc=$?
	kill "$dpid" 2>/dev/null
	exit $rc
fi

if [ $# -ge 1 ]; then ANTS=$1; HERDS=${2:-$1}; [ $# -ge 2 ] || { [ "$HERDS" -gt 100 ] && HERDS=100; }; fi
BROADWAYD="$BB/.work/gtk4-bin/usr/bin/gtk4-broadwayd"
if [ ! -x "$BROADWAYD" ]; then
	BROADWAYD=$(command -v gtk4-broadwayd 2>/dev/null || true)
fi
[ -n "$BROADWAYD" ] || skip "нет gtk4-broadwayd (пакет libgtk-4-bin)"
[ -x "$INSTALL/blackbox" ] || { echo "test-ants-gui: нет $INSTALL/blackbox — соберите tools/build64.sh" >&2; exit 2; }
probe=$(unshare -rmn true 2>&1) || skip "unshare -rmn недоступен: $probe"

work=$(mktemp -d "${TMPDIR:-/tmp}/bbantsgui.XXXXXX") || exit 1
mkdir -m 700 "$work/runtime" || { rm -rf "$work"; exit 1; }
trap 'rm -rf "$work"' EXIT INT TERM

pass=0
while [ $pass -lt 3 ]; do
	pass=$((pass + 1))
	if "$BB/tools/go64.sh" LinInit ObxAnts ObxAntsNode ObxAntsView Obx_devAntsGui >"$work/compile.log" 2>&1; then break; fi
	if [ $pass -eq 3 ]; then
		echo "test-ants-gui: компиляция не удалась:" >&2
		tail -40 "$work/compile.log" >&2; exit 1
	fi
done

unshare -rmn sh "$0" --inner "$work" "$BROADWAYD" "$ANTS" "$HERDS"
rc=$?
grep -E '^(ObxAntsGui:|ObxAnts:)' "$work/out" | tail -30 || true
if [ $rc -ne 0 ] || ! grep -q 'ObxAntsGui: ok=1' "$work/out"; then
	echo "test-ants-gui: провал (код $rc)" >&2
	tail -40 "$work/out" >&2
	for f in /tmp/ObxAnts/run-*/log-N*.txt; do [ -f "$f" ] && { echo "--- $f" >&2; tail -8 "$f" >&2; }; done
	exit 1
fi
exit 0
