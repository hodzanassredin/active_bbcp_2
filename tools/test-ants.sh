#!/bin/bash
# Муравьи в кластере: узлы ObxAntsNode в отдельных процессах blackbox-console.
#
#   tools/test-ants.sh                 # один прогон: 100 000 муравьёв в 100 стадах
#   tools/test-ants.sh --runs 5        # пять прогонов подряд
#   tools/test-ants.sh --tls           # узлы на TLS 1.3 (сертификаты — tools/cluster-certs.sh)
#   tools/test-ants.sh --ants 60 --herds 60   # муравей на актор: стад столько же, сколько муравьёв
#   tools/test-ants.sh --million       # 1 000 000 муравьёв в 100 стадах
#   tools/test-ants.sh --step 150 --tick 20   # период шага стад и тик узла, мс
#   tools/test-ants.sh --keep          # оставить каталог прогона .work/ants-keep
#
# Стадо — виртуальный актор ObxAnts; проверки идут по стадам и по числу
# муравьёв в них. Прогон:
#   1. три узла N0..N2 (они же держат журнал и службу состава); ждём, пока
#      каждое стадо водит ровно один узел, муравьёв в стадах столько, сколько
#      задано, и все стада сделали по пять шагов;
#   2. вступает N3, затем N4: новому узлу уходит его доля стад, прочие
#      остаются у прежних узлов, счётчик шагов ни у кого не убывает, прежние
#      владельцы отдают воплощения (migrations);
#   3. kill -9 узла N1: его стада поднимаются у соседей с прежним счётчиком;
#   4. выход N3 из состава (файл leave-N3): его стада расходятся по узлам;
#   5. пауза (файл pause): еда в гнезде равна сумме принесённого стадами,
#      шагов не по порядку нет (gaps=0), счётчики не убывали (regress=0);
#   6. сверка состояния (Obx_devAnts.Check): каждое стадо принесло столько,
#      сколько приносит стадо, прошедшее те же шаги без переездов и падений.
# В журналах узлов допустим только трап 70 (ActorPersist: конфликт записи
# второй копии ключа — так журнал оставляет одного пишущего).
#
# Все процессы живут в своём сетевом пространстве (unshare -rmn): порты
# 21000..21099 заняты только внутри него.
# Перед прогоном нужна собранная установка: tools/build64.sh --no-help.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

RUNS=1
TLS=0
KEEP=0
ANTS=100000
HERDS=""
STEP=150
TICK=20

INNER=0
while [ $# -gt 0 ]; do
	case "$1" in
		--runs) RUNS="${2:-1}"; shift 2;;
		--tls) TLS=1; shift;;
		--keep) KEEP=1; shift;;
		--ants) ANTS="${2:-60}"; shift 2;;
		--herds) HERDS="${2:-}"; shift 2;;
		--million) ANTS=1000000; HERDS=100; shift;;
		--tick) TICK="${2:-20}"; shift 2;;
		--step) STEP="${2:-150}"; shift 2;;
		-h|--help) sed -n '2,33p' "$0"; exit 0;;
		--inner) shift; INNER=1; break;;
		*) echo "test-ants: неизвестный ключ $1" >&2; exit 2;;
	esac
done

# --- внутренняя часть: исполняется в своём сетевом пространстве -------------------

if [ "$INNER" = 1 ]; then
	WORK="$1"; INSTALL="$2"; RUNS="$3"; TLS="$4"; CERTDIR="$5"; ANTS="$6"; STEP="$7"; KEEP="$8"; HERDS="$9"; TICK="${10}"
	declare -A PIDS
	FAILED=0
	SLOW=1; [ "$TLS" = 1 ] && SLOW=4
	TLSARGS=""; [ "$TLS" = 1 ] && TLSARGS="--TLS=1 --CERTDIR=$CERTDIR"

	say() { printf 'ants: %s\n' "$*"; }

	launch() {
		local dir=$1 i=$2
		( cd "$INSTALL" && exec env LD_LIBRARY_PATH="$INSTALL" \
			./blackbox-console --DIR="$dir" --IDX="$i" --ANTS="$ANTS" --HERDS="$HERDS" --STEP="$STEP" --TICK="$TICK" --VIEW=0 --LIFE=900 $TLSARGS \
			< "$dir/cmd" >> "$dir/log-N$i.txt" 2>&1 ) &
		PIDS[$i]=$!
	}

	killpid() { kill -9 "$1" 2>/dev/null; wait "$1" 2>/dev/null; }

	stop_all() {
		local dir=$1 i
		touch "$dir/stop"; sleep 0.4
		for i in "${!PIDS[@]}"; do killpid "${PIDS[$i]}"; done
		PIDS=()
	}

	bad() {
		local dir=$1 what=$2 i
		echo "FAIL ants: $what (каталог $dir)" >&2
		for i in "${!PIDS[@]}"; do
			echo "--- N$i: $(cat "$dir/N$i.status" 2>/dev/null)" >&2
			tail -12 "$dir/log-N$i.txt" 2>/dev/null >&2
		done
		for i in "${!PIDS[@]}"; do killpid "${PIDS[$i]}"; done
		PIDS=()
		FAILED=1
		return 1
	}

	field() { sed -n "s/.*\b$2=\([0-9-]*\).*/\1/p" "$1" 2>/dev/null | head -1; }

	# census ЖИВЫЕ... — строки "стадо узел шаги принесено пропуски муравьёв"
	# по файлам N<i>.ants живых узлов.
	census() {
		local dir=$1 i; shift
		for i in "$@"; do
			[ -f "$dir/N$i.ants" ] || sleep 0.03	# узел заменяет файл: между удалением и переименованием его нет
			[ -f "$dir/N$i.ants" ] && awk -v n="$i" 'NF >= 5 { print $1, n, $2, $4, $5, $3 }' "$dir/N$i.ants" 2>/dev/null
		done
	}

	# settled КАТАЛОГ ЖИВЫЕ... — каждый живой узел видит всех живых, каждое
	# стадо водит ровно один узел, муравьёв в стадах — сколько задано.
	settled() {
		local dir=$1 i k; shift
		k=$#
		for i in "$@"; do
			[ "$(field "$dir/N$i.status" alive)" = "$k" ] || return 1
			[ "$(field "$dir/N$i.status" joined)" = 1 ] || return 1
		done
		census "$dir" "$@" | awk -v want="$HERDS" -v ants="$ANTS" '
			{ c[$1]++; heads += $6 }
			END { n = 0; for (a in c) { n++; if (c[a] != 1) exit 1 }; exit (n == want && heads == ants) ? 0 : 1 }'
	}

	# wait_settled КАТАЛОГ СЕКУНД ЖИВЫЕ... — два подряд удачных опроса.
	wait_settled() {
		local dir=$1 sec=$2 n good=0; shift 2
		n=$((sec * 10))
		while [ "$n" -gt 0 ]; do
			if settled "$dir" "$@"; then
				good=$((good + 1)); [ "$good" -ge 2 ] && return 0
			else good=0
			fi
			sleep 0.1; n=$((n - 1))
		done
		return 1
	}

	# snapshot КАТАЛОГ ФАЙЛ ЖИВЫЕ... — "стадо узел шаги" по каждому стаду.
	snapshot() {
		local dir=$1 out=$2; shift 2
		census "$dir" "$@" | awk '{ print $1, $2, $3 }' | sort -n > "$out"
	}

	min_steps() { awk 'BEGIN { m = -1 } { if (m < 0 || $3 < m) m = $3 } END { print (m < 0) ? 0 : m }' "$1"; }

	# wait_steps КАТАЛОГ СЕКУНД МИНИМУМ ЖИВЫЕ... — все стада сделали не меньше МИНИМУМ шагов.
	wait_steps() {
		local dir=$1 sec=$2 min=$3 n; shift 3
		n=$((sec * 5))
		while [ "$n" -gt 0 ]; do
			snapshot "$dir" "$dir/now.snap" "$@"
			if [ "$(wc -l < "$dir/now.snap")" = "$HERDS" ] && [ "$(min_steps "$dir/now.snap")" -ge "$min" ]; then return 0; fi
			sleep 0.2; n=$((n - 1))
		done
		return 1
	}

	# not_back ДО ПОСЛЕ — счётчик шагов ни у одного стада не убавился.
	not_back() {
		awk 'NR == FNR { was[$1] = $3; next } { if ($3 < was[$1]) { bad++; print "стадо " $1 ": было " was[$1] ", стало " $3 > "/dev/stderr" } } END { exit bad ? 1 : 0 }' "$1" "$2"
	}

	# moved ДО ПОСЛЕ — сколько стад сменили узел.
	moved() { awk 'NR == FNR { was[$1] = $2; next } { if ($2 != was[$1]) n++ } END { print n + 0 }' "$1" "$2"; }
	# moved_not_to ДО ПОСЛЕ УЗЕЛ — сколько сменили узел не на УЗЕЛ.
	moved_not_to() { awk -v t="$3" 'NR == FNR { was[$1] = $2; next } { if ($2 != was[$1] && $2 != t) n++ } END { print n + 0 }' "$1" "$2"; }
	on_node() { awk -v t="$2" '$2 == t { n++ } END { print n + 0 }' "$1"; }
	# heads КАТАЛОГ УЗЕЛ — сколько муравьёв в стадах узла.
	heads() { census "$1" "$2" | awk '{ n += $6 } END { print n + 0 }'; }
	# rss_mb PID... — наибольшая и суммарная резидентная память процессов, МБ.
	rss_mb() {
		local p
		for p in "$@"; do sed -n 's/^VmRSS:[ \t]*\([0-9]*\) kB/\1/p' "/proc/$p/status" 2>/dev/null; done \
			| awk '{ s += $1; if ($1 > m) m = $1 } END { printf "%d/%d", m / 1024, s / 1024 }'
	}

	check_traps() {
		local dir=$1 f code bad=0
		TRAPS70=0
		for f in "$dir"/log-N*.txt; do
			[ -f "$f" ] || continue
			while read -r code; do
				if [ "$code" = 70 ]; then TRAPS70=$((TRAPS70 + 1)); else echo "трап $code в $f" >&2; bad=1; fi
			done < <(grep -A2 'TRAP REPORT - BEGIN' "$f" | sed -n 's/^\([0-9][0-9]*\)\b.*/\1/p; s/^Illegal.*/999/p; s/^.*[Ee]xception.*/998/p')
		done
		return $bad
	}

	add_node() {
		# add_node КАТАЛОГ НОМЕР ПРЕЖНИЕ... — вступление узла и проверки переезда
		local dir=$1 i=$2 t0 t1 mv wrong share migr k j; shift 2
		wait_steps "$dir" $((30 * SLOW)) "$MINSTEPS" "$@" || { bad "$dir" "перед N$i стада не идут"; return 1; }
		snapshot "$dir" "$dir/before-$i.snap" "$@"
		migr=0; for j in "$@"; do migr=$((migr + $(field "$dir/N$j.status" migrations))); done
		t0=$(date +%s%N)
		launch "$dir" "$i"
		wait_settled "$dir" $((60 * SLOW)) "$@" "$i" || { bad "$dir" "N$i: состав не сошёлся"; return 1; }
		t1=$(date +%s%N)
		snapshot "$dir" "$dir/after-$i.snap" "$@" "$i"
		not_back "$dir/before-$i.snap" "$dir/after-$i.snap" || { bad "$dir" "N$i: счётчик шагов убавился"; return 1; }
		mv=$(moved "$dir/before-$i.snap" "$dir/after-$i.snap")
		wrong=$(moved_not_to "$dir/before-$i.snap" "$dir/after-$i.snap" "$i")
		share=$(on_node "$dir/after-$i.snap" "$i")
		k=$(($# + 1))
		# доля нового узла — около HERDS/k; границы — от трети до удвоенной доли
		[ "$share" -ge $((HERDS / (3 * k))) ] && [ "$share" -le $((2 * HERDS / k + 1)) ] \
			|| { bad "$dir" "N$i: доля $share из $HERDS стад при $k узлах"; return 1; }
		[ "$wrong" = 0 ] || { bad "$dir" "N$i: $wrong стад переехали не к новому узлу"; return 1; }
		[ "$mv" = "$share" ] || { bad "$dir" "N$i: переехало $mv, у нового узла $share"; return 1; }
		sleep 0.5
		k=0; for j in "$@"; do k=$((k + $(field "$dir/N$j.status" migrations))); done
		[ $((k - migr)) -ge "$share" ] \
			|| { bad "$dir" "N$i: прежние узлы отдали $((k - migr)) воплощений, а переехало $share"; return 1; }
		say "N$i вступил: к нему переехало $share стад из $HERDS ($(heads "$dir" "$i") муравьёв из $ANTS) за $(((t1 - t0) / 1000000)) мс, прежние узлы отдали $((k - migr)) воплощений"
		MEAS="$MEAS join$i=$share/$(heads "$dir" "$i")/$(((t1 - t0) / 1000000))ms"
		return 0
	}

	run_ants() {
		local dir=$1 i t0 t1 lost total sum gaps regress k chk rss rate
		mkdir -p "$dir"
		echo 'ObxAntsNode.Run' > "$dir/cmd"
		PIDS=(); MEAS=""; MINSTEPS=5

		for i in 0 1 2; do launch "$dir" "$i"; done
		wait_settled "$dir" $((90 * SLOW)) 0 1 2 || { bad "$dir" "три узла не сошлись"; return 1; }
		say "три узла: $(heads "$dir" 0) + $(heads "$dir" 1) + $(heads "$dir" 2) муравьёв в $(on_node <(census "$dir" 0 1 2) 0) + $(on_node <(census "$dir" 0 1 2) 1) + $(on_node <(census "$dir" 0 1 2) 2) стадах"

		add_node "$dir" 3 0 1 2 || return 1
		add_node "$dir" 4 0 1 2 3 || return 1

		# kill -9: узел N1 (с ним — по узлу журнала и службы состава)
		MINSTEPS=$(($(min_steps "$dir/after-4.snap") + 3))
		wait_steps "$dir" $((30 * SLOW)) "$MINSTEPS" 0 1 2 3 4 || { bad "$dir" "перед убийством стада не идут"; return 1; }
		snapshot "$dir" "$dir/before-kill.snap" 0 1 2 3 4
		lost=$(on_node "$dir/before-kill.snap" 1)
		rss=$(rss_mb "${PIDS[@]}")
		# темп: записей шага в общий журнал за три секунды на пяти узлах
		k=$(census "$dir" 0 1 2 3 4 | awk '{ s += $3 } END { print s + 0 }')
		sleep 3
		rate=$(( ($(census "$dir" 0 1 2 3 4 | awk '{ s += $3 } END { print s + 0 }') - k) / 3 ))
		t0=$(date +%s%N)
		killpid "${PIDS[1]}"; unset 'PIDS[1]'
		rm -f "$dir/N1.ants" "$dir/N1.status"
		wait_settled "$dir" $((90 * SLOW)) 0 2 3 4 || { bad "$dir" "после убийства N1 состав не сошёлся"; return 1; }
		t1=$(date +%s%N)
		snapshot "$dir" "$dir/after-kill.snap" 0 2 3 4
		not_back "$dir/before-kill.snap" "$dir/after-kill.snap" || { bad "$dir" "убийство N1: счётчик шагов убавился"; return 1; }
		[ "$lost" -gt 0 ] || { bad "$dir" "у N1 не было стад"; return 1; }
		say "N1 убит: его $lost стад поднялись у соседей за $(((t1 - t0) / 1000000)) мс"
		MEAS="$MEAS kill=$lost/$(((t1 - t0) / 1000000))ms"

		# выход из состава: N3
		MINSTEPS=$(($(min_steps "$dir/after-kill.snap") + 3))
		wait_steps "$dir" $((30 * SLOW)) "$MINSTEPS" 0 2 3 4 || { bad "$dir" "перед выходом стада не идут"; return 1; }
		snapshot "$dir" "$dir/before-leave.snap" 0 2 3 4
		lost=$(on_node "$dir/before-leave.snap" 3)
		t0=$(date +%s%N)
		touch "$dir/leave-N3"
		k=100; while kill -0 "${PIDS[3]}" 2>/dev/null && [ "$k" -gt 0 ]; do sleep 0.1; k=$((k - 1)); done
		kill -0 "${PIDS[3]}" 2>/dev/null && { bad "$dir" "N3 не завершился после выхода"; return 1; }
		wait "${PIDS[3]}" 2>/dev/null; unset 'PIDS[3]'
		rm -f "$dir/N3.ants" "$dir/N3.status"
		wait_settled "$dir" $((60 * SLOW)) 0 2 4 || { bad "$dir" "после выхода N3 состав не сошёлся"; return 1; }
		t1=$(date +%s%N)
		snapshot "$dir" "$dir/after-leave.snap" 0 2 4
		not_back "$dir/before-leave.snap" "$dir/after-leave.snap" || { bad "$dir" "выход N3: счётчик шагов убавился"; return 1; }
		say "N3 вышел: его $lost стад разошлись по узлам за $(((t1 - t0) / 1000000)) мс"
		MEAS="$MEAS leave=$lost/$(((t1 - t0) / 1000000))ms"

		# пауза: стада стоят, гнездо получает всю еду
		MINSTEPS=$(($(min_steps "$dir/after-leave.snap") + 3))
		wait_steps "$dir" $((30 * SLOW)) "$MINSTEPS" 0 2 4 || { bad "$dir" "после выхода стада не идут"; return 1; }
		touch "$dir/pause"
		k=$((150 * SLOW)); sum=-1; total=-2
		while [ "$k" -gt 0 ]; do
			sleep 0.2
			if settled "$dir" 0 2 4; then
				sum=$(census "$dir" 0 2 4 | awk '{ s += $4 } END { print s + 0 }')
				total=0
				for i in 0 2 4; do
					t0=$(field "$dir/N$i.status" total); [ "${t0:-0}" -gt "$total" ] && total=$t0
				done
				[ "$sum" = "$total" ] && [ "$sum" -gt 0 ] && break
			fi
			k=$((k - 1))
		done
		[ "$sum" = "$total" ] && [ "$sum" -gt 0 ] || { bad "$dir" "еда: стада принесли $sum, в гнезде $total"; return 1; }
		gaps=$(census "$dir" 0 2 4 | awk '{ s += $5 } END { print s + 0 }')
		regress=0; for i in 0 2 4; do regress=$((regress + $(field "$dir/N$i.status" regress))); done
		[ "$gaps" = 0 ] || { bad "$dir" "шагов не по порядку: $gaps"; return 1; }
		[ "$regress" = 0 ] || { bad "$dir" "счётчик шагов убывал у пастуха: $regress"; return 1; }
		k=$(census "$dir" 0 2 4 | awk '{ s += $3 * $6 } END { printf "%d", s }')
		check_traps "$dir" || { bad "$dir" "трап в журнале узла"; return 1; }
		# состояние после переездов и падения — то же, что у пути без них
		census "$dir" 0 2 4 | awk '{ print $1, $3, $4 }' > "$dir/check.txt"
		echo 'Obx_devAnts.Check' > "$dir/cmd-check"
		chk=$( cd "$INSTALL" && env LD_LIBRARY_PATH="$INSTALL" timeout 600 \
			./blackbox-console --DIR="$dir" --ANTS="$ANTS" --HERDS="$HERDS" < "$dir/cmd-check" 2>&1 | grep -a '^ObxAntsCheck:' )
		[ "$chk" = "ObxAntsCheck: herds=$HERDS ants=$ANTS bad=0" ] \
			|| { bad "$dir" "сверка состояния: ${chk:-нет ответа}"; return 1; }
		say "итог: муравьёв $ANTS в $HERDS стадах, шагов муравьёв $k, еды $sum = в гнезде $total, пропусков 0, состояние всех стад сошлось с путём без переездов, конфликтов записи (трап 70) $TRAPS70, на пяти узлах $rate шагов стад в секунду, память узлов (наибольшая/сумма пяти) $rss МБ"
		MEAS="$MEAS steps=$k food=$sum traps70=$TRAPS70 rate=$rate/s rss=${rss}MB"
		stop_all "$dir"
		return 0
	}

	ip link set lo up || exit 2
	run=0
	while [ "$run" -lt "$RUNS" ] && [ "$FAILED" = 0 ]; do
		run=$((run + 1))
		d="$WORK/run-$run"
		say "прогон $run из $RUNS"
		run_ants "$d" || break
		printf '%s\n' "$MEAS" | sed 's/^ //' >> "$WORK/measurements.txt"
		[ "$KEEP" = 1 ] || rm -rf "$d"
		say "прогон $run: ок"
	done
	if [ "$FAILED" = 0 ]; then say "все $RUNS прогонов прошли"; exit 0; fi
	exit 1
fi

# --- внешняя часть: проверки, компиляция, запуск в сетевом пространстве ------------

[ -x "$INTERP" ] || { echo "test-ants: нет $INTERP — соберите tools/build64.sh" >&2; exit 2; }
probe=$(unshare -rmn true 2>&1) || { echo "SKIP test-ants: unshare -rmn недоступен: $probe"; exit 0; }

if [ "$KEEP" = 1 ]; then
	work="$BB/.work/ants-keep"
	rm -rf "$work"
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "${TMPDIR:-/tmp}/bbants.XXXXXX") || exit 1
fi
clean() { [ "$KEEP" = 1 ] && echo "ants: каталог прогона $work" >&2 || rm -rf "$work"; }
trap clean EXIT INT TERM

pass=0
while [ "$pass" -lt 3 ]; do
	pass=$((pass + 1))
	if "$BB/tools/go64.sh" ObxAnts ObxAntsNode Obx_devAnts >"$work/compile.log" 2>&1; then break; fi
	if [ "$pass" -eq 3 ]; then
		echo "test-ants: компиляция не удалась:" >&2
		tail -40 "$work/compile.log" >&2; exit 1
	fi
done

CERTDIR="-"
if [ "$TLS" = 1 ]; then
	CERTDIR="$work/certs"
	"$BB/tools/cluster-certs.sh" "$CERTDIR" N0 N1 N2 N3 N4 N5 N6 N7 K0 K1 K2 K3 K4 K5 K6 K7 J0 J1 J2 M0 M1 M2 V >"$work/certs.log" 2>&1 \
		|| { cat "$work/certs.log" >&2; exit 1; }
fi

if [ -z "$HERDS" ]; then HERDS=$ANTS; [ "$HERDS" -gt 100 ] && HERDS=100; fi
echo "ants: прогонов $RUNS, муравьёв $ANTS, стад $HERDS, шаг $STEP мс, tls:$TLS"
unshare -rmn bash "$0" --inner "$work" "$INSTALL" "$RUNS" "$TLS" "$CERTDIR" "$ANTS" "$STEP" "$KEEP" "$HERDS" "$TICK"
rc=$?
if [ -f "$work/measurements.txt" ]; then
	echo "ants: замеры:"
	sed 's/^/  /' "$work/measurements.txt"
fi
exit $rc
