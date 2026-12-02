#!/bin/bash
# Стресс-тест акторов: сколько акторов создаётся и живы ли они при этом.
#
#   tools/stress-actors.sh --quick              # секунды: маленькая лестница всех режимов, один повтор
#   tools/stress-actors.sh                      # полная лестница всех режимов, три повтора ступени
#   tools/stress-actors.sh --mode plain,state   # только названные режимы
#   tools/stress-actors.sh --mode plain --ladder "1000000 2000000"
#   tools/stress-actors.sh --repeats 1          # повторов ступени
#   tools/stress-actors.sh --limit-mb 24000     # предел памяти на ступень (все её процессы), МБ
#   tools/stress-actors.sh --reserve-mb 20000   # столько MemAvailable должно остаться после ступени, МБ
#   tools/stress-actors.sh --out файл           # куда писать строки STRESS (иначе .work/stress/results.txt)
#   tools/stress-actors.sh --keep               # не удалять каталоги прогонов кластера
#
# Режимы:
#   plain   — простые акторы на пуле ActorRun в одном процессе (Actor_devStress);
#   state   — акторы с записью и счётчиком, поведение в стеке поведений;
#   own     — акторы с собственной задачей и стеком (Props.dedicated);
#   grain   — виртуальные акторы ActorGrain на одном узле, журнал в памяти
#             (Actor_devGrain.Stress);
#   nodes   — P процессов по N простых акторов, письма между узлами по
#             ActorNetTcp (Actor_devStressNode.Nodes);
#   cluster — виртуальные акторы на RaftJournal в 3 и 5 процессах, вступление
#             ещё одного узла (Actor_devStressNode.Cluster).
#
# Одна ступень — свои процессы blackbox-console. Память: ступень не
# начинается, если после неё MemAvailable оказалась бы меньше резерва или
# оценка ступени больше предела; процесс идёт в своей области systemd
# (MemoryMax), а где её нет — под ulimit -v; сценарий сам смотрит VmRSS и
# снимает процесс по PID при выходе за оценку; модуль перестаёт создавать
# акторов, когда куча вышла за --BUDGETMB. Ступень, чья куча больше
# GC_HEAP_MB (4 ГБ индекса кластеров ядра), идёт без сборки мусора (--GC=0);
# первая такая ступень перед этим пробуется со сборкой под пределом времени.
#
# Строки результата: "STRESS mode=… n=… phase=… ключ=значение …" — в файле
# --out с добавленными run= и gc=; в конце печатается сводка: наименьшее и
# наибольшее значение каждого числа по повторам. Код 0 — каждая ступень
# дошла до phase=done или остановлена ожидаемым пределом; в режиме --quick
# любая неудача ступени даёт код 1.
#
# Режимам nodes и cluster нужно своё сетевое пространство (unshare -rmn):
# порты 21000..21099 заняты только внутри него. Перед прогоном нужна
# собранная установка: tools/build64.sh --no-help.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

QUICK=0
MODES=all
LADDER=""
REPEATS=""
LIMIT=24000
RESERVE=20000
OUT=""
KEEP=0
INNER=0
STEP_TMO=1200
GC_TMO=240
GC_HEAP_MB=3900

while [ $# -gt 0 ]; do
	case "$1" in
		--quick) QUICK=1; shift;;
		--mode) MODES="${2:-all}"; shift 2;;
		--ladder) LADDER="${2:-}"; shift 2;;
		--repeats) REPEATS="${2:-3}"; shift 2;;
		--limit-mb) LIMIT="${2:-24000}"; shift 2;;
		--reserve-mb) RESERVE="${2:-20000}"; shift 2;;
		--out) OUT="${2:-}"; shift 2;;
		--keep) KEEP=1; shift;;
		--timeout) STEP_TMO="${2:-1200}"; shift 2;;
		--inner) INNER=1; shift;;
		-h|--help) sed -n '2,42p' "$0"; exit 0;;
		*) echo "stress-actors: неизвестный ключ $1" >&2; exit 2;;
	esac
done
[ "$MODES" = all ] && MODES="plain,state,own,grain,nodes,cluster"
if [ -z "$REPEATS" ]; then if [ "$QUICK" = 1 ]; then REPEATS=1; else REPEATS=3; fi; fi
[ -n "$OUT" ] || OUT="$BB/.work/stress/results.txt"
WORK="$BB/.work/stress"
has_mode() { case ",$MODES," in *",$1,"*) return 0;; esac; return 1; }

# --- внешняя часть: компиляция и своё сетевое пространство -------------------------

if [ "$INNER" = 0 ]; then
	[ -x "$INTERP" ] || { echo "stress-actors: нет $INTERP — соберите tools/build64.sh" >&2; exit 2; }
	mkdir -p "$WORK" "$(dirname "$OUT")" || exit 1
	pass=0
	while [ "$pass" -lt 3 ]; do
		pass=$((pass + 1))
		if "$BB/tools/go64.sh" UnitAssert Actor_devStress Actor_devGrain ObxAnts ObxAntsNode Actor_devStressNode \
				>"$WORK/compile.log" 2>&1; then break; fi
		if [ "$pass" -eq 3 ]; then
			echo "stress-actors: компиляция не удалась:" >&2; tail -40 "$WORK/compile.log" >&2; exit 1
		fi
	done
	: > "$OUT"
	args=(--inner --mode "$MODES" --repeats "$REPEATS" --limit-mb "$LIMIT" --reserve-mb "$RESERVE" --out "$OUT" --timeout "$STEP_TMO")
	[ "$QUICK" = 1 ] && args+=(--quick)
	[ "$KEEP" = 1 ] && args+=(--keep)
	[ -n "$LADDER" ] && args+=(--ladder "$LADDER")
	if has_mode nodes || has_mode cluster; then
		if probe=$(unshare -rmn true 2>&1); then
			exec unshare -rmn bash "$0" "${args[@]}"
		fi
		echo "stress-actors: unshare -rmn недоступен ($probe): режимы nodes и cluster пропущены" >&2
		MODES=$(printf '%s' "$MODES" | sed 's/nodes//; s/cluster//')
		args[2]="$MODES"
	fi
	exec bash "$0" "${args[@]}"
fi

# --- внутренняя часть ------------------------------------------------------------------

FAILED=0
PROBED_GC=0
declare -A PIDS

say() { printf 'stress: %s\n' "$*"; }
emit() { printf '%s\n' "$*" | tee -a "$OUT"; }
field() { sed -n "s/.*\b$2=\([0-9-]*\).*/\1/p" "$1" 2>/dev/null | head -1; }
avail_mb() { awk '/^MemAvailable:/ { print int($2 / 1024) }' /proc/meminfo; }
rss_mb() { awk '/^VmRSS:/ { print int($2 / 1024) }' "/proc/$1/status" 2>/dev/null || echo 0; }

SCOPE=0
if systemd-run --user --scope -q -p MemoryMax=64M true >/dev/null 2>&1; then SCOPE=1; fi

# mem_ok МБ — ступень помещается в предел и оставляет резерв машине.
mem_ok() {
	local need=$1 avail
	avail=$(avail_mb)
	[ "$need" -le "$LIMIT" ] && [ $((avail - need)) -ge "$RESERVE" ]
}

# launch МБ УЛИМИТ КОМАНДЫ ЖУРНАЛ параметры… — процесс blackbox-console с пределом памяти; PID — в LASTPID.
launch() {
	local mem=$1 ulim=$2 cmd=$3 log=$4
	shift 4
	(
		cd "$INSTALL" || exit 1
		export LD_LIBRARY_PATH="$INSTALL"
		[ "$ulim" = 1 ] && ulimit -v $(( (mem + 1024) * 1024 ))
		if [ "$SCOPE" = 1 ]; then
			exec systemd-run --user --scope -q -p "MemoryMax=${mem}M" -p MemorySwapMax=0 \
				./blackbox-console "$@" < "$cmd" >> "$log" 2>&1
		fi
		exec ./blackbox-console "$@" < "$cmd" >> "$log" 2>&1
	) &
	LASTPID=$!
}

killpid() { kill -9 "$1" 2>/dev/null; wait "$1" 2>/dev/null; }

# guard МБ — снять по PID процессы ступени, чья резидентная память больше МБ; 1 — снял.
guard() {
	local mem=$1 i r
	for i in "${!PIDS[@]}"; do
		r=$(rss_mb "${PIDS[$i]}"); r=${r:-0}
		if [ "$r" -gt "$mem" ]; then
			say "процесс ${PIDS[$i]} занял $r МБ при оценке $mem МБ — снят"
			for i in "${!PIDS[@]}"; do killpid "${PIDS[$i]}"; done
			PIDS=()
			return 1
		fi
	done
	return 0
}

stop_all() { local i; for i in "${!PIDS[@]}"; do killpid "${PIDS[$i]}"; done; PIDS=(); }

# --- один процесс: plain, state, own, grain -----------------------------------------

# Оценка байт на актор: по ней считаются предел памяти ступени и выбор --GC=0.
bytes_of() { case "$1" in plain) echo 1000;; state) echo 1150;; own) echo 6500;; grain) echo 4500;; esac; }

# single РЕЖИМ N ПОВТОР СБОРКА ПРЕДЕЛ_ВРЕМЕНИ — одна ступень в одном процессе; RESULT — done, budget, fail, timeout, rss, skip.
single() {
	local mode=$1 n=$2 run=$3 gc=$4 tmo=$5 heap mem ulim log cmd t0 r rc
	heap=$(( n * $(bytes_of "$mode") / 1048576 ))
	mem=$(( heap * 115 / 100 + 500 ))
	if [ "$gc" = 0 ]; then	# без сборки мусор всех фаз остаётся в куче: ещё 250 байт на актор, но не выше предела
		mem=$(( mem + n * 250 / 1048576 ))
		[ "$mem" -gt "$LIMIT" ] && [ $(( heap + 500 )) -le "$LIMIT" ] && mem=$LIMIT
	fi
	if ! mem_ok "$mem"; then
		emit "STRESS mode=$mode n=$n phase=verdict result=skip needMb=$mem availMb=$(avail_mb) limitMb=$LIMIT run=$run gc=$gc"
		RESULT=skip; return 0
	fi
	ulim=1; [ "$mode" = own ] && ulim=0	# стеки задач — адреса без памяти: ulimit -v режет их раньше дела
	log="$WORK/step-$mode-$n-$run-gc$gc.log"; cmd="$WORK/cmd-$mode"
	: > "$log"
	if [ "$mode" = grain ]; then echo 'Actor_devGrain.Stress' > "$cmd"; else echo 'Actor_devStress.Run' > "$cmd"; fi
	PIDS=()
	launch "$mem" "$ulim" "$cmd" "$log" --MODE="$mode" --N="$n" --GC="$gc" --BUDGETMB=$((mem - 300)) \
		--ROUNDS="$ROUNDS" --PACEMS="$PACEMS" --RALLYMS="$RALLYMS" --ASKS="$ASKS"
	PIDS[0]=$LASTPID
	t0=$SECONDS; RESULT=""
	while kill -0 "${PIDS[0]}" 2>/dev/null; do
		if ! guard $((mem - 100)); then RESULT=rss; break; fi
		if [ $((SECONDS - t0)) -ge "$tmo" ]; then stop_all; RESULT=timeout; break; fi
		sleep 0.2
	done
	rc=0
	if [ -z "$RESULT" ]; then wait "${PIDS[0]}" 2>/dev/null; rc=$?; fi
	PIDS=()
	grep -a '^STRESS ' "$log" | sed "s/\$/ run=$run gc=$gc/" >> "$OUT"
	if [ -z "$RESULT" ]; then
		if grep -aq 'phase=done ok=1' "$log"; then RESULT=done
		elif grep -aq 'stop=budget' "$log"; then RESULT=budget
		else RESULT=fail
		fi
	fi
	r=$(grep -a 'phase=create' "$log" | head -1)
	emit "STRESS mode=$mode n=$n phase=verdict result=$RESULT code=$rc sec=$((SECONDS - t0)) memMb=$mem created=$(field "$log" created) run=$run gc=$gc"
	[ "$RESULT" = done ] && [ "$KEEP" = 0 ] && rm -f "$log"
	return 0
}

# ladder РЕЖИМ ступени… — лестница режима в одном процессе.
ladder() {
	local mode=$1 n run heap gc stopped=0
	shift
	for n in "$@"; do
		heap=$(( n * $(bytes_of "$mode") / 1048576 ))
		gc=1
		if [ "$heap" -gt "$GC_HEAP_MB" ] && [ "$mode" != own ]; then
			gc=0
			if [ "$PROBED_GC" != "$mode" ]; then	# одна проба со сборкой: видно, что она не кончается
				PROBED_GC=$mode
				single "$mode" "$n" 0 1 "$GC_TMO"
			fi
		fi
		for run in $(seq 1 "$REPEATS"); do
			single "$mode" "$n" "$run" "$gc" "$STEP_TMO"
			case "$RESULT" in
				done) ;;
				skip) stopped=1; break;;
				*) [ "$QUICK" = 1 ] && FAILED=1; stopped=1;;	# ступень отказа тоже идёт все повторы
			esac
		done
		[ "$stopped" = 1 ] && break
	done
}

# --- nodes: P процессов по N акторов -----------------------------------------------------

# wait_files КАТАЛОГ СУФФИКС ЧИСЛО СЕКУНД МБ — ждать файлов N<i>СУФФИКС от всех узлов.
wait_files() {
	local dir=$1 suf=$2 k=$3 sec=$4 mem=$5 t0=$SECONDS i have
	while :; do
		have=0
		for ((i = 0; i < k; i++)); do [ -f "$dir/N$i$suf" ] && have=$((have + 1)); done
		[ "$have" = "$k" ] && return 0
		guard "$mem" || return 2
		for i in "${!PIDS[@]}"; do kill -0 "${PIDS[$i]}" 2>/dev/null || return 3; done
		[ $((SECONDS - t0)) -ge "$sec" ] && return 1
		sleep 0.1
	done
}

nodes_step() {
	local p=$1 n=$2 via=$3 run=$4 dir mem i rc t0
	mem=$(( n * 2200 / 1048576 * 115 / 100 + 500 ))	# на узел: куча акторов и столько же мусора до первой сборки
	if ! mem_ok $((mem * p)); then
		emit "STRESS mode=nodes n=$n procs=$p via=$via phase=verdict result=skip needMb=$((mem * p)) availMb=$(avail_mb) run=$run gc=1"
		RESULT=skip; return 0
	fi
	dir="$WORK/nodes-$p-$n-$via-$run"; rm -rf "$dir"; mkdir -p "$dir"
	echo 'Actor_devStressNode.Nodes' > "$dir/cmd"
	PIDS=(); t0=$SECONDS
	for ((i = 0; i < p; i++)); do
		launch "$mem" 1 "$dir/cmd" "$dir/log-N$i.txt" --DIR="$dir" --IDX="$i" --PROCS="$p" --N="$n" --VIA="$via" \
			--BALLS="$NODE_BALLS" --RALLYMS="$NODE_MS"
		PIDS[$i]=$LASTPID
	done
	RESULT=done
	wait_files "$dir" .ready "$p" "$STEP_TMO" $((mem - 100)); rc=$?
	if [ "$rc" = 0 ]; then
		touch "$dir/go"
		wait_files "$dir" .done "$p" $((NODE_MS / 1000 + 60)) $((mem - 100)); rc=$?
	fi
	[ "$rc" = 0 ] || RESULT="fail$rc"
	touch "$dir/stop"; sleep 0.3
	stop_all
	cat "$dir"/log-N*.txt 2>/dev/null | grep -a '^STRESS ' | sed "s/\$/ run=$run gc=1/" >> "$OUT"
	cat "$dir"/log-N*.txt 2>/dev/null | grep -a '^STRESS ' | awk -v p="$p" -v n="$n" -v via="$via" -v run="$run" -v res="$RESULT" -v sec=$((SECONDS - t0)) '
		{
			for (i = 1; i <= NF; i++) { split($i, kv, "="); v[kv[1]] = kv[2] }
			trips += v["tripsPerSec"]; frames += v["framesPerSec"]; rss += v["rssMb"]; refused += v["refused"]
			if (v["p99ns"] > p99) p99 = v["p99ns"]; if (v["p50ns"] > p50) p50 = v["p50ns"]; if (v["maxns"] > mx) mx = v["maxns"]
			if (v["createMs"] > cr) cr = v["createMs"]; k++
		}
		END {
			printf "STRESS mode=nodes n=%d procs=%d via=%s phase=total result=%s nodes=%d actors=%d createMs=%d rssMb=%d tripsPerSec=%d framesPerSec=%d refused=%d p50ns=%d p99ns=%d maxns=%d sec=%d run=%s gc=1\n",
				n, p, via, res, k, n * p, cr, rss, trips, frames, refused, p50, p99, mx, sec, run
		}' | tee -a "$OUT"
	[ "$KEEP" = 1 ] || rm -rf "$dir"
	return 0
}

# --- cluster: виртуальные акторы на RaftJournal ------------------------------------------

# all_have КАТАЛОГ ФАЗА ключ=значение… узлы… — каждый узел в этой фазе и с такими полями.
status_sum() { local dir=$1 key=$2 s=0 i v; shift 2; for i in "$@"; do v=$(field "$dir/N$i.status" "$key"); s=$((s + ${v:-0})); done; echo "$s"; }
status_max() { local dir=$1 key=$2 s=0 i v; shift 2; for i in "$@"; do v=$(field "$dir/N$i.status" "$key"); [ "${v:-0}" -gt "$s" ] && s=$v; done; echo "$s"; }
in_phase() {
	local dir=$1 ph=$2 i; shift 2
	for i in "$@"; do grep -aq "^phase=$ph " "$dir/N$i.status" 2>/dev/null || return 1; done
	return 0
}
joined_all() {
	local dir=$1 k=$2 i; shift 2
	for i in "$@"; do
		[ "$(field "$dir/N$i.status" alive)" = "$k" ] || return 1
		[ "$(field "$dir/N$i.status" joined)" = 1 ] || return 1
		[ "$(field "$dir/N$i.status" lists)" -ge 2 ] 2>/dev/null || return 1
	done
	return 0
}
# until СЕКУНД МБ команда… — ждать, пока команда не даст 0; смотрит память и живость узлов.
until_ok() {
	local sec=$1 mem=$2 t0=$SECONDS i; shift 2
	while ! "$@"; do
		guard "$mem" || return 2
		for i in "${!PIDS[@]}"; do kill -0 "${PIDS[$i]}" 2>/dev/null || return 3; done
		[ $((SECONDS - t0)) -ge "$sec" ] && return 1
		sleep 0.1
	done
	return 0
}
swept() { local dir=$1 ph=$2; shift 2; in_phase "$dir" "$ph" "$@" && [ "$(status_sum "$dir" left "$@")" = 0 ]; }
phase() { printf '%s' "$2" > "$1/phase.tmp" && mv "$1/phase.tmp" "$1/phase"; }
now_ms() { echo $(( $(date +%s%N) / 1000000 )); }

# rate КАТАЛОГ ФАЗА СЕКУНД МБ узлы… — письма фазы за окно; печатает "ответов_в_секунду p50 p99 max потеряно".
rate() {
	local dir=$1 ph=$2 sec=$3 mem=$4 a0 a1 t0 t1; shift 4
	phase "$dir" "$ph"
	until_ok 20 "$mem" in_phase "$dir" "$ph" "$@" || { echo "0 0 0 0 0"; return 1; }
	sleep 1
	a0=$(status_sum "$dir" acks "$@"); t0=$(now_ms)
	sleep "$sec"
	a1=$(status_sum "$dir" acks "$@"); t1=$(now_ms)
	echo "$(( (a1 - a0) * 1000 / (t1 - t0) )) $(status_max "$dir" p50ns "$@") $(status_max "$dir" p99ns "$@") $(status_max "$dir" maxns "$@") $(status_sum "$dir" lost "$@")"
}

cluster_step() {
	local p=$1 g=$2 run=$3 dir mem i rc t0 t1 base nodes all act sw q w j moved traps t70 r
	mem=$(( g * 16000 / 1048576 + 700 ))	# на узел: с запасом на случай, когда все ключи у одного узла
	if ! mem_ok $((mem * (p + 1))); then
		emit "STRESS mode=cluster n=$g procs=$p phase=verdict result=skip needMb=$((mem * (p + 1))) availMb=$(avail_mb) run=$run gc=1"
		RESULT=skip; return 0
	fi
	dir="$WORK/cluster-$p-$g-$run"; rm -rf "$dir"; mkdir -p "$dir"
	echo 'Actor_devStressNode.Cluster' > "$dir/cmd"
	base="STRESS mode=cluster n=$g procs=$p"
	nodes=$(seq 0 $((p - 1)) | tr '\n' ' '); all="$nodes$p"
	phase "$dir" idle
	PIDS=(); RESULT=done; t0=$(now_ms)
	for i in $nodes; do
		launch "$mem" 1 "$dir/cmd" "$dir/log-N$i.txt" --DIR="$dir" --IDX="$i" --PROCS="$p" --KEYS="$g" --WINDOW="$WINDOW" --TICK=20
		PIDS[$i]=$LASTPID
	done
	until_ok 90 $((mem - 100)) joined_all "$dir" "$p" $nodes || { RESULT=fail-join; }
	if [ "$RESULT" = done ]; then
		emit "$base phase=start ms=$(( $(now_ms) - t0 )) run=$run gc=1"
		# подъём: каждый ключ получает первое письмо
		t0=$(now_ms); phase "$dir" sweep1
		until_ok "$STEP_TMO" $((mem - 100)) swept "$dir" sweep1 $nodes || RESULT=fail-activate
		t1=$(now_ms); act=$(status_sum "$dir" active $nodes)
		emit "$base phase=activate ms=$((t1 - t0)) perSec=$(( g * 1000 / (t1 - t0 + 1) )) active=$act lost=$(status_sum "$dir" lost $nodes) rssMb=$(status_sum "$dir" rssMb $nodes) rssMaxMb=$(status_max "$dir" rssMb $nodes) heapMb=$(status_sum "$dir" heapMb $nodes) run=$run gc=1"
	fi
	if [ "$RESULT" = done ]; then
		q=$(rate "$dir" quiet1 "$CL_SEC" $((mem - 100)) $nodes); set -- $q
		emit "$base phase=quiet lettersPerSec=$1 p50ns=$2 p99ns=$3 maxns=$4 lost=$5 active=$(status_sum "$dir" active $nodes) run=$run gc=1"
		w=$(rate "$dir" write1 "$CL_SEC" $((mem - 100)) $nodes); set -- $w
		emit "$base phase=write lettersPerSec=$1 p50ns=$2 p99ns=$3 maxns=$4 lost=$5 run=$run gc=1"
		# вступление узла под письмами без записи
		phase "$dir" quietjoin
		until_ok 20 $((mem - 100)) in_phase "$dir" quietjoin $nodes; sleep 1
		t0=$(now_ms)
		launch "$mem" 1 "$dir/cmd" "$dir/log-N$p.txt" --DIR="$dir" --IDX="$p" --PROCS="$p" --KEYS="$g" --WINDOW="$WINDOW" --TICK=20
		PIDS[$p]=$LASTPID
		until_ok 120 $((mem - 100)) joined_all "$dir" $((p + 1)) $all || RESULT=fail-newnode
		t1=$(now_ms)
		# переезд: счётчик ушедших воплощений перестал расти
		moved=-1
		while [ "$RESULT" = done ]; do
			j=$(status_sum "$dir" migrations $nodes)
			[ "$j" = "$moved" ] && break
			moved=$j; sleep 1
			guard $((mem - 100)) || RESULT=rss
		done
		emit "$base phase=join joinMs=$((t1 - t0)) movedMs=$(( $(now_ms) - t0 )) moved=$moved newActive=$(field "$dir/N$p.status" active) active=$(status_sum "$dir" active $all) lettersPerSecAvg=$(( $(status_sum "$dir" acks $nodes) * 1000 / ($(now_ms) - t0 + 1000) )) p99ns=$(status_max "$dir" p99ns $nodes) maxns=$(status_max "$dir" maxns $nodes) lost=$(status_sum "$dir" lost $nodes) run=$run gc=1"
	fi
	if [ "$RESULT" = done ]; then
		# второй обход: переехавшие ключи поднимаются у новых владельцев
		t0=$(now_ms); phase "$dir" sweep2
		until_ok "$STEP_TMO" $((mem - 100)) swept "$dir" sweep2 $nodes || RESULT=fail-resweep
		emit "$base phase=resweep ms=$(( $(now_ms) - t0 )) active=$(status_sum "$dir" active $all) newActive=$(field "$dir/N$p.status" active) lost=$(status_sum "$dir" lost $nodes) rssMb=$(status_sum "$dir" rssMb $all) run=$run gc=1"
	fi
	touch "$dir/stop"; sleep 0.5
	stop_all
	traps=$(cat "$dir"/log-N*.txt 2>/dev/null | grep -ac 'TRAP REPORT - BEGIN')
	t70=$(cat "$dir"/log-N*.txt 2>/dev/null | grep -a -A2 'TRAP REPORT - BEGIN' | grep -ac '^70\b')
	emit "$base phase=verdict result=$RESULT traps=$traps traps70=$t70 run=$run gc=1"
	if [ "$RESULT" != done ]; then
		for i in $all; do echo "--- N$i: $(cat "$dir/N$i.status" 2>/dev/null)" >&2; tail -5 "$dir/log-N$i.txt" 2>/dev/null >&2; done
	fi
	[ "$KEEP" = 1 ] || rm -rf "$dir"
	return 0
}

# --- лестницы ----------------------------------------------------------------------------

if [ "$QUICK" = 1 ]; then
	ROUNDS=1; PACEMS=300; RALLYMS=200; ASKS=200
	L_PLAIN="1000 20000"; L_STATE="1000 20000"; L_OWN="1000 5000"; L_GRAIN="2000"
	L_NODES="2:5000"; NODE_BALLS=50; NODE_MS=500
	L_CLUSTER="3:150"; WINDOW=16; CL_SEC=2
else
	ROUNDS=3; PACEMS=1000; RALLYMS=1000; ASKS=2000
	L_PLAIN="10000 100000 300000 1000000 2000000 3000000 4000000 5000000 10000000 20000000"
	L_STATE="10000 100000 300000 1000000 2000000 3000000 4000000 10000000"
	L_OWN="1000 10000 30000 100000 200000 400000 600000"
	L_GRAIN="1000 10000 100000 300000 700000 1000000"
	L_NODES="2:100000 4:100000 8:100000 2:1000000 4:1000000 8:1000000 8:2000000"; NODE_BALLS=200; NODE_MS=3000
	L_CLUSTER="3:1000 3:10000 3:30000 5:1000 5:10000 5:30000"; WINDOW=32; CL_SEC=5
fi
if [ -n "$LADDER" ]; then
	L_PLAIN=$LADDER; L_STATE=$LADDER; L_OWN=$LADDER; L_GRAIN=$LADDER; L_NODES=$LADDER; L_CLUSTER=$LADDER
fi

trap 'stop_all' EXIT INT TERM
say "повторов ступени $REPEATS, предел $LIMIT МБ, резерв машине $RESERVE МБ, MemAvailable $(avail_mb) МБ, область systemd: $SCOPE, load average $(cut -d' ' -f1-3 /proc/loadavg)"
ip link set lo up 2>/dev/null

has_mode plain && ladder plain $L_PLAIN
has_mode state && ladder state $L_STATE
has_mode own && ladder own $L_OWN
has_mode grain && ladder grain $L_GRAIN

if has_mode nodes; then
	for step in $L_NODES; do
		p=${step%%:*}; n=${step##*:}
		for via in actor hub; do
			for run in $(seq 1 "$REPEATS"); do
				nodes_step "$p" "$n" "$via" "$run"
				[ "$RESULT" = done ] || { [ "$QUICK" = 1 ] && [ "$RESULT" != skip ] && FAILED=1; break; }
			done
		done
	done
fi

if has_mode cluster; then
	for step in $L_CLUSTER; do
		p=${step%%:*}; g=${step##*:}
		for run in $(seq 1 "$REPEATS"); do
			cluster_step "$p" "$g" "$run"
			[ "$RESULT" = done ] || { [ "$QUICK" = 1 ] && [ "$RESULT" != skip ] && FAILED=1; break; }
		done
	done
fi

# --- сводка: наименьшее и наибольшее по повторам ----------------------------------------

echo "stress: сводка (наименьшее..наибольшее по повторам), полные строки — $OUT"
awk '
	/^STRESS / {
		mode = ""; n = ""; ph = ""; gc = ""; extra = ""
		for (i = 2; i <= NF; i++) {
			split($i, kv, "="); k = kv[1]; v = kv[2]
			if (k == "mode") mode = v; else if (k == "n") n = v; else if (k == "phase") ph = v
			else if (k == "gc") gc = v; else if (k == "procs" || k == "via") extra = extra " " $i
		}
		if (ph == "rally" && mode == "nodes") next	# по узлам: в сводку идёт строка total
		id = mode " n=" n extra " gc=" gc " " ph
		if (!(id in seen)) { seen[id] = 1; order[++cnt] = id }
		for (i = 2; i <= NF; i++) {
			split($i, kv, "="); k = kv[1]; v = kv[2]
			if (k == "mode" || k == "n" || k == "phase" || k == "gc" || k == "run" || k == "procs" || k == "via" || k == "idx") continue
			key = id SUBSEP k
			if (v !~ /^-?[0-9]+$/) {
				if (!(key in kseen)) { kseen[key] = 1; keys[id] = keys[id] " " k; txt[key] = v }
				else if (index("," txt[key] ",", "," v ",") == 0) txt[key] = txt[key] "," v
				continue
			}
			if (!(key in kseen)) { kseen[key] = 1; keys[id] = keys[id] " " k; lo[key] = v; hi[key] = v }
			if (v + 0 < lo[key] + 0) lo[key] = v
			if (v + 0 > hi[key] + 0) hi[key] = v
		}
	}
	END {
		for (c = 1; c <= cnt; c++) {
			id = order[c]; line = "SUMMARY " id
			m = split(keys[id], ks, " ")
			for (i = 1; i <= m; i++) {
				key = id SUBSEP ks[i]
				if (key in txt) line = line " " ks[i] "=" txt[key]
				else if (lo[key] == hi[key]) line = line " " ks[i] "=" lo[key]
				else line = line " " ks[i] "=" lo[key] ".." hi[key]
			}
			print line
		}
	}' "$OUT"

if [ "$FAILED" = 0 ]; then say "готово"; exit 0; fi
say "есть неудачные ступени"
exit 1
