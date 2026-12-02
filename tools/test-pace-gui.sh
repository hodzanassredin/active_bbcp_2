#!/bin/sh
# Исполнитель ActorV в главном цикле окна BlackBox: частота кадров, задержка письма, простой (ADR 0069).
#
#   tools/test-pace-gui.sh [--measure]
#
# BlackBox идёт на gtk4-broadwayd; команда Actor_devVGui.Run (хук --BB_RUN) в живом цикле GTK меряет
# кадры актора с таймером ActorV.After(16 мс), задержку письма из таймера GLib (37 мс — не кратен
# 50 мс) и процессорное время простоя. Пороги ниже. Затем тот же прогон с порчей --PACE_MUT=1
# («таймер GLib не ставится на срок»: цикл просыпается только на 50-миллисекундном сердцебиении) —
# пороги обязаны покраснеть, иначе проверка ничего не ловит. --measure — только напечатать числа.
# Всё идёт в своём сетевом пространстве (unshare -rmn); DISPLAY пользователя не используется.
# Нет gtk4-broadwayd — SKIP.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

TMO=60
# Пороги (десятые доли: fps_x10 450 = 45 кадров/с).
MIN_FPS_X10=450
MAX_LAT_AVG_X10=60	# средняя задержка письма не больше 6 мс
MAX_LAT_MAX=20	# наибольшая — не больше 20 мс
MAX_IDLE_X10=30	# процессор простоя не больше 3 % (десятые доли процента)

skip() { echo "SKIP ActorVGui: $*"; exit 0; }

if [ "${1:-}" = --inner ]; then
	work=$2; BROADWAYD=$3; mut=$4
	ip link set lo up || exit 2
	rt="$work/runtime"
	d=100
	socket="$rt/broadway$((d + 1)).socket"
	XDG_RUNTIME_DIR="$rt" "$BROADWAYD" -p $((d + 8080)) ":$d" >"$work/daemon.log" 2>&1 &
	dpid=$!
	i=0
	while [ ! -S "$socket" ] && [ $i -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
	if [ ! -S "$socket" ]; then
		echo "test-pace-gui: gtk4-broadwayd не поднялся:" >&2
		cat "$work/daemon.log" >&2; kill "$dpid" 2>/dev/null; exit 1
	fi
	(
		cd "$INSTALL" &&
		env -u DISPLAY XDG_RUNTIME_DIR="$rt" GDK_BACKEND=broadway BROADWAY_DISPLAY=":$d" \
			LD_LIBRARY_PATH="$INSTALL" timeout -s KILL "$TMO" ./blackbox --BB_RUN="Actor_devVGui.Run" --PACE_MUT="$mut"
	) >"$work/out.$mut" 2>&1
	rc=$?
	kill "$dpid" 2>/dev/null
	exit $rc
fi

MEASURE=0; [ "${1:-}" = --measure ] && MEASURE=1

BROADWAYD="$BB/.work/gtk4-bin/usr/bin/gtk4-broadwayd"
if [ ! -x "$BROADWAYD" ]; then
	BROADWAYD=$(command -v gtk4-broadwayd 2>/dev/null || true)
fi
[ -n "$BROADWAYD" ] || skip "нет gtk4-broadwayd (пакет libgtk-4-bin)"
[ -x "$INSTALL/blackbox" ] || { echo "test-pace-gui: нет $INSTALL/blackbox — соберите tools/build64.sh" >&2; exit 2; }
probe=$(unshare -rmn true 2>&1) || skip "unshare -rmn недоступен: $probe"

work=$(mktemp -d "${TMPDIR:-/tmp}/bbpacegui.XXXXXX") || exit 1
mkdir -m 700 "$work/runtime" || { rm -rf "$work"; exit 1; }
trap 'rm -rf "$work"' EXIT INT TERM

mods="ActorV Actor_devVGui"
[ -f "$BB/Lin/Mod/Pace.cp" ] && mods="LinPace LinInit $mods"
pass=0
while [ $pass -lt 3 ]; do
	pass=$((pass + 1))
	if "$BB/tools/go64.sh" $mods >"$work/compile.log" 2>&1; then break; fi
	if [ $pass -eq 3 ]; then
		echo "test-pace-gui: компиляция не удалась:" >&2
		tail -40 "$work/compile.log" >&2; exit 1
	fi
done

# val <файл> <ключ> — число из строки «ActorVGui: ключ=число».
val() { sed -n "s/^ActorVGui: $2=//p" "$1" | tail -1; }

# verdict <файл> — 0, если все пороги соблюдены; печатает числа.
verdict() {
	f=$1; bad=0
	fps=$(val "$f" fps_x10); la=$(val "$f" latency_avg_x10); lm=$(val "$f" latency_max); idle=$(val "$f" idle_cpu_x10); al=$(val "$f" heap_allocs)
	if [ -z "$fps" ] || [ -z "$la" ] || [ -z "$lm" ] || [ -z "$idle" ]; then
		echo "  нет чисел в выводе" >&2; return 2
	fi
	echo "  кадров/с $((fps / 10)).$((fps % 10)), задержка письма: средняя $((la / 10)).$((la % 10)) мс, наибольшая $lm мс, процессор простоя $((idle / 10)).$((idle % 10)) %, выделений кучи за кадры $al"
	[ "$fps" -ge $MIN_FPS_X10 ] || { echo "  КРАСНО: кадров/с меньше $((MIN_FPS_X10 / 10))"; bad=1; }
	[ "$la" -le $MAX_LAT_AVG_X10 ] || { echo "  КРАСНО: средняя задержка письма больше $((MAX_LAT_AVG_X10 / 10)) мс"; bad=1; }
	[ "$lm" -le $MAX_LAT_MAX ] || { echo "  КРАСНО: наибольшая задержка больше $MAX_LAT_MAX мс"; bad=1; }
	[ "$idle" -le $MAX_IDLE_X10 ] || { echo "  КРАСНО: процессор простоя больше $((MAX_IDLE_X10 / 10)) %"; bad=1; }
	return $bad
}

echo "test-pace-gui: исполнитель в главном цикле"
unshare -rmn sh "$0" --inner "$work" "$BROADWAYD" 0
rc=$?
if [ $rc -ne 0 ] || ! grep -q 'ActorVGui: done=1' "$work/out.0"; then
	echo "test-pace-gui: провал (код $rc)" >&2; tail -30 "$work/out.0" >&2; exit 1
fi
verdict "$work/out.0"; v=$?
[ "$MEASURE" -eq 1 ] && exit 0
[ $v -eq 0 ] || { echo "test-pace-gui: провал порогов" >&2; exit 1; }

echo "test-pace-gui: порча «таймер GLib не ставится на срок» должна краснеть"
unshare -rmn sh "$0" --inner "$work" "$BROADWAYD" 1
rc=$?
if [ $rc -ne 0 ] || ! grep -q 'ActorVGui: done=1' "$work/out.1"; then
	echo "test-pace-gui: прогон с порчей не завершился (код $rc)" >&2; tail -30 "$work/out.1" >&2; exit 1
fi
verdict "$work/out.1"; m=$?
if [ $m -eq 0 ]; then
	echo "test-pace-gui: порча не поймана: пороги зелёные при отключённом таймере" >&2; exit 1
fi
echo "test-pace-gui: порча поймана, ok=1"
exit 0
