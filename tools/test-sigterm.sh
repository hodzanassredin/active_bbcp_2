#!/bin/sh
# SIGTERM — штатный выход BlackBox: флаг, CLOSE модулей, код 143; не трап (ADR 0190).
#
#   tools/test-sigterm.sh [--kernel std|active] [--no-traffic]
#
# Обработчик SIGTERM только ставит Kernel.termSignal; консольный цикл (ConsInterp.Run), главный цикл GUI (Loop) и окно Gl3d
# (Gl3dWin.Poll) замечают флаг и выходят, Kernel.Quit исполняет CLOSE модулей и выходит с кодом 143. Команда, которая флаг не
# опрашивает, выходит по второму SIGTERM сразу (без CLOSE). Случаи (stdin консоли — FIFO, открыт всё время):
#   idle    — консоль ждёт команду; один SIGTERM: выход за 5 с, код 143, «CLOSE Lin_devSigTerm», без «TRAP REPORT»;
#   poll    — команда опрашивает флаг (Lin_devSigTerm.Poll): то же;
#   spin    — команда флаг не опрашивает (Lin_devSigTerm.Spin): после первого SIGTERM жива, второй — выход 143, без трапа;
#   порча   — ConsInterp.mutNoTermFlag (цикл не видит флаг): проверка idle должна быть красной (ядро active; в консоли std
#             прерванное сигналом чтение само даёт конец ввода);
#   traffic — (ядро active) Gl3dTraffic.Run, 20 000 машин, 8 нитей, SDL offscreen под `timeout 8` (SIGTERM, как в ADR 0170):
#             выход до -k, «рабочих нитей 8», CLOSE, без трапа.
# До правки SIGTERM шёл в Kernel.HandleTrap: отчёт трапа с номером 0 там, где застал главную нить, процесс жил дальше.
# Журналы — в $TMPDIR (под tools/iso.sh — свой /tmp).
set -u
traffic=1
kernel=""
while [ $# -gt 0 ]; do
	case "$1" in
		--kernel) kernel="$2"; shift 2;;
		--no-traffic) traffic=0; shift;;
		*) echo "test-sigterm: неизвестный ключ $1" >&2; exit 2;;
	esac
done
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
[ -n "$kernel" ] && set_kernel "$kernel"
[ -x "$INTERP" ] || { echo "test-sigterm: нет $INTERP — соберите tools/build64.sh --kernel $BB_KERNEL" >&2; exit 2; }
work=$(mktemp -d "${TMPDIR:-/tmp}/sigterm.XXXXXX") || exit 2
fail=0

if ! "$BB/tools/go64.sh" Lin_devSigTerm >"$work/compile.log" 2>&1; then
	echo "test-sigterm: FAIL компиляция Lin_devSigTerm:"; tail -20 "$work/compile.log"; exit 1
fi

alive() { kill -0 "$1" 2>/dev/null; }
waitgone() {	# pid, десятые доли секунды; 0 — вышел
	i=0; while alive "$1" && [ $i -lt "$2" ]; do sleep 0.1; i=$((i + 1)); done
	! alive "$1"
}

# run <имя> <команды через ;> — консоль со stdin из FIFO; pid в $pid, журнал $work/<имя>.log, запись в FIFO — fd 3.
run() {
	log="$work/$1.log"; fifo="$work/$1.in"
	mkfifo "$fifo"
	(cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" exec "$INTERP" <"$fifo" >"$log" 2>&1) &
	pid=$!
	exec 3>"$fifo"
	printf '%s\n' "$2;Lin_devSigTerm.Ready" | tr ';' '\n' >&3
	# сигнал — только когда команды исполнены (иначе SIGTERM прерывает чтение строки, и конец ввода выводит из цикла сам)
	i=0; while ! grep -q "Lin_devSigTerm: ready" "$log" 2>/dev/null && [ $i -lt 300 ]; do sleep 0.1; i=$((i + 1)); done
	sleep 0.3
}
finish() {	# закрыть stdin и добить, если жив
	exec 3>&-
	alive "$pid" && kill -KILL "$pid" 2>/dev/null
	wait "$pid" 2>/dev/null
}

# check_clean <имя> <rc> <нужен ли CLOSE 1|0>: 0 — годится
check_clean() {
	ok=0
	if grep -q "TRAP REPORT" "$work/$1.log"; then echo "  $1: отчёт трапа:"; grep -a -A6 -m1 "TRAP REPORT - BEGIN" "$work/$1.log"; ok=1; fi
	[ "$2" -eq 143 ] || { echo "  $1: код выхода $2, ждали 143"; ok=1; }
	if [ "$3" -eq 1 ]; then
		grep -q "CLOSE Lin_devSigTerm" "$work/$1.log" || { echo "  $1: CLOSE модуля не исполнен"; ok=1; }
	fi
	return $ok
}

# idle-проверка; аргумент — команды до ожидания. 0 — зелёная.
idle_case() {
	run "$1" "$2"
	kill -TERM "$pid"
	if waitgone "$pid" 50; then
		wait "$pid"; rc=$?; exec 3>&-
		check_clean "$1" "$rc" 1; return $?
	fi
	echo "  $1: жива через 5 с после SIGTERM"
	kill -TERM "$pid"; waitgone "$pid" 30; finish; return 1
}

# --- idle ---
if idle_case idle "Lin_devSigTerm.Load"; then echo "test-sigterm: idle — CLOSE и 143"; else echo "test-sigterm: FAIL idle"; fail=1; fi

# --- poll ---
run poll "Lin_devSigTerm.Load;Lin_devSigTerm.Ready;Lin_devSigTerm.Poll"
kill -TERM "$pid"
if waitgone "$pid" 50; then
	wait "$pid"; rc=$?; exec 3>&-
	if check_clean poll "$rc" 1; then echo "test-sigterm: poll — CLOSE и 143"; else echo "test-sigterm: FAIL poll"; fail=1; fi
else
	echo "test-sigterm: FAIL poll — жива через 5 с после SIGTERM"; finish; fail=1
fi

# --- spin: второй SIGTERM ---
run spin "Lin_devSigTerm.Load;Lin_devSigTerm.Ready;Lin_devSigTerm.Spin"
kill -TERM "$pid"
sleep 1
if ! alive "$pid"; then
	echo "test-sigterm: FAIL spin — вышла по первому SIGTERM, хотя флаг не опрашивает"; fail=1; wait "$pid"; exec 3>&-
else
	kill -TERM "$pid"
	if waitgone "$pid" 50; then
		wait "$pid"; rc=$?; exec 3>&-
		if check_clean spin "$rc" 0; then echo "test-sigterm: spin — второй SIGTERM, 143"; else echo "test-sigterm: FAIL spin"; fail=1; fi
	else
		echo "test-sigterm: FAIL spin — жива после второго SIGTERM"; finish; fail=1
	fi
fi

# --- порча: цикл не видит флаг (только active: в консоли std прерванное сигналом чтение само даёт «конец ввода», цикл
#     выходит и без флага — Quit всё равно даёт CLOSE и 143 по флагу) ---
if [ "$BB_KERNEL" != active ]; then
	echo "test-sigterm: порча mutNoTermFlag — только на ядре active"
elif idle_case mut "Lin_devSigTerm.Load;Lin_devSigTerm.MutNoFlag" >"$work/mut.out"; then
	echo "test-sigterm: FAIL порча mutNoTermFlag не поймана"; fail=1
else
	echo "test-sigterm: порча mutNoTermFlag ловится: $(head -1 "$work/mut.out")"
fi

# --- консольный 3D-трафик под timeout (SIGTERM) ---
if [ $traffic -eq 1 ] && [ "$BB_KERNEL" = active ]; then
	mods="ActorV LinPace Gl3dSdl Gl3dGl Gl3dGlRaw Gl3dGlx Gl3dShader Gl3dGlf Gl3dMem Gl3dWin Gl3dCity0 ObxSun ActorVGrain ActorVRemind ActorVWindow ObxCityMap ObxCity ObxTrafficMap ObxTrafficBus ObxTraffic ObxTrafficPed ObxTrafficBld ObxTrafficDem ObxTrafficLc ObxTrafficCity Gl3dSky Gl3dAudioSynth Gl3dAudio Gl3dTraffic"
	if ! "$BB/tools/go64.sh" $mods >"$work/compile-gl3d.log" 2>&1; then
		echo "test-sigterm: FAIL компиляция Gl3d:"; tail -20 "$work/compile-gl3d.log"; fail=1
	else
		log="$work/traffic.log"; fifo="$work/traffic.in"; mkfifo "$fifo"
		(cd "$INSTALL" && SDL_VIDEODRIVER=offscreen LD_LIBRARY_PATH="$INSTALL" \
			exec timeout -k 10 8 "$INTERP" --CARS=20000 --THREADS=8 <"$fifo" >"$log" 2>&1) &
		tpid=$!
		exec 3>"$fifo"; printf 'Lin_devSigTerm.Load\nGl3dTraffic.Run\n' >&3
		wait "$tpid"; rc=$?; exec 3>&-
		ok=1
		grep -q "рабочих нитей *8" "$log" || { echo "  traffic: не запущено 8 нитей"; ok=0; }
		if grep -q "TRAP REPORT" "$log"; then echo "  traffic: отчёт трапа:"; grep -a -A8 -m1 "TRAP REPORT - BEGIN" "$log"; ok=0; fi
		grep -q "CLOSE Lin_devSigTerm" "$log" || { echo "  traffic: CLOSE модуля не исполнен"; ok=0; }
		[ "$rc" -eq 124 ] || { echo "  traffic: код timeout $rc, ждали 124 (выход сам после SIGTERM, до -k)"; ok=0; }
		if [ $ok -eq 1 ]; then echo "test-sigterm: Gl3dTraffic.Run 8 с, SIGTERM — окно закрыто, CLOSE, без трапа"; else echo "test-sigterm: FAIL traffic"; fail=1; fi
	fi
fi

if [ $fail -ne 0 ]; then
	keep="$BB/.work/logs/sigterm-fail-$$"; mkdir -p "$keep"; cp "$work"/*.log "$work"/*.out "$keep"/ 2>/dev/null
	echo "test-sigterm: журналы — $keep"
fi
rm -rf "$work"
if [ $fail -eq 0 ]; then echo "test-sigterm: ok"; else echo "test-sigterm: FAIL"; fi
exit $fail
