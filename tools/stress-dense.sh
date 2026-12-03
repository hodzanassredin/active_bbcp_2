#!/bin/bash
# Стресс-тест плотных акторов (ActorDense): сколько их создаётся, сколько
# памяти занимает актор и зависит ли пауза сборки мусора от их числа.
#
#   tools/stress-dense.sh --quick              # секунды: 100 тысяч и миллион, один повтор
#   tools/stress-dense.sh                      # 1, 10 и 100 миллионов, три повтора ступени
#   tools/stress-dense.sh --ladder "1000000 2000000"
#   tools/stress-dense.sh --repeats 1          # повторов ступени
#   tools/stress-dense.sh --limit-mb 24000     # предел памяти на ступень, МБ
#   tools/stress-dense.sh --reserve-mb 20000   # столько MemAvailable должно остаться после ступени, МБ
#   tools/stress-dense.sh --out файл           # куда писать строки STRESS (иначе .work/stress/dense.txt)
#   tools/stress-dense.sh --keep               # не удалять журналы ступеней
#
# Одна ступень — свой процесс blackbox-console с командой
# Actor_devDenseStress.Run (фазы — в описании модуля). Память, как в
# tools/stress-actors.sh: ступень не начинается, если её оценка больше
# предела или после неё MemAvailable оказалась бы меньше резерва; процесс
# идёт в своей области systemd (MemoryMax); сценарий сам смотрит VmRSS и
# снимает процесс по PID при выходе за оценку. ulimit -v не ставится:
# участки ActorDense — адреса, занятые памятью только там, где их трогали.
#
# Оценка ступени — 90 байт на актор и 500 МБ: 20 байт ячейка, 40 байт
# письмо в очереди при «письме каждому», ещё два объёма ячеек при удвоении
# участка и при снимке. Снимок и контроль «очередь в куче» идут только на
# ступенях до 50 миллионов: их буфер — объект кучи, а куча ядра работает
# до 4 ГБ. Ступень, чья оценка больше предела, идёт в коротком виде —
# создание, сборка, письма пачками и случайные пары (--TICK=0 --GROW=0) —
# с оценкой 23 байта на актор: ячейки и их копия при последнем удвоении.
#
# Строки результата: "STRESS mode=dense n=… phase=… ключ=значение …" — в
# файле --out с добавленными run= и gc=1; в конце печатается сводка:
# наименьшее и наибольшее значение каждого числа по повторам. Код 0 —
# каждая ступень дошла до phase=done ok=1 или пропущена по памяти; любая
# другая неудача ступени даёт код 1.
#
# Перед прогоном нужна собранная установка: tools/build64.sh --no-help.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

QUICK=0
LADDER=""
REPEATS=""
LIMIT=24000
RESERVE=20000
OUT=""
KEEP=0
STEP_TMO=1200
HEAP_MAX=50000000	# до стольких акторов снимок и контрольная очередь помещаются в кучу

while [ $# -gt 0 ]; do
	case "$1" in
		--quick) QUICK=1; shift;;
		--ladder) LADDER="${2:-}"; shift 2;;
		--repeats) REPEATS="${2:-3}"; shift 2;;
		--limit-mb) LIMIT="${2:-24000}"; shift 2;;
		--reserve-mb) RESERVE="${2:-20000}"; shift 2;;
		--out) OUT="${2:-}"; shift 2;;
		--keep) KEEP=1; shift;;
		--timeout) STEP_TMO="${2:-1200}"; shift 2;;
		-h|--help) sed -n '2,35p' "$0"; exit 0;;
		*) echo "stress-dense: неизвестный ключ $1" >&2; exit 2;;
	esac
done
if [ -z "$REPEATS" ]; then if [ "$QUICK" = 1 ]; then REPEATS=1; else REPEATS=3; fi; fi
WORK="$BB/.work/stress"
[ -n "$OUT" ] || OUT="$WORK/dense.txt"

[ -x "$INTERP" ] || { echo "stress-dense: нет $INTERP — соберите tools/build64.sh" >&2; exit 2; }
mkdir -p "$WORK" "$(dirname "$OUT")" || exit 1
pass=0
while [ "$pass" -lt 3 ]; do
	pass=$((pass + 1))
	if "$BB/tools/go64.sh" ActorDense UnitAssert Actor_devVStressUtil Actor_devDenseStress >"$WORK/dense-compile.log" 2>&1; then break; fi
	if [ "$pass" -eq 3 ]; then
		echo "stress-dense: компиляция не удалась:" >&2; tail -40 "$WORK/dense-compile.log" >&2; exit 1
	fi
done
: > "$OUT"

FAILED=0
PID=""

say() { printf 'stress: %s\n' "$*"; }
emit() { printf '%s\n' "$*" | tee -a "$OUT"; }
avail_mb() { awk '/^MemAvailable:/ { print int($2 / 1024) }' /proc/meminfo; }
status_mb() { awk -v k="$2:" '$1 == k { print int($2 / 1024) }' "/proc/$1/status" 2>/dev/null; }

SCOPE=0
if systemd-run --user --scope -q -p MemoryMax=64M true >/dev/null 2>&1; then SCOPE=1; fi

stop_step() { [ -n "$PID" ] && { kill -9 "$PID" 2>/dev/null; wait "$PID" 2>/dev/null; }; PID=""; }
trap 'stop_step' EXIT INT TERM

# step N ПОВТОР — одна ступень в одном процессе; RESULT — done, fail, timeout, rss, skip.
step() {
	local n=$1 run=$2 mem log cmd t0 r peak rc big full
	mem=$(( n * 90 / 1048576 + 500 )); full=1
	if [ "$mem" -gt "$LIMIT" ]; then	# только создание, сборка, письма пачками и случайные пары
		full=0; mem=$(( n * 23 / 1048576 + 500 ))
	fi
	if [ "$mem" -gt "$LIMIT" ] || [ $(( $(avail_mb) - mem )) -lt "$RESERVE" ]; then
		emit "STRESS mode=dense n=$n phase=verdict result=skip needMb=$mem availMb=$(avail_mb) limitMb=$LIMIT run=$run gc=1"
		RESULT=skip; return 0
	fi
	big=1; [ "$n" -gt "$HEAP_MAX" ] && big=0
	log="$WORK/step-dense-$n-$run.log"; cmd="$WORK/cmd-dense"
	: > "$log"; echo 'Actor_devDenseStress.Run' > "$cmd"
	(
		cd "$INSTALL" || exit 1
		export LD_LIBRARY_PATH="$INSTALL"
		if [ "$SCOPE" = 1 ]; then
			exec systemd-run --user --scope -q -p "MemoryMax=${mem}M" -p MemorySwapMax=0 \
				./blackbox-console --N="$n" --ROUNDS="$ROUNDS" --GCROUNDS="$GCROUNDS" --RALLYMS="$RALLYMS" \
				--SAVE="$big" --HEAPQ="$big" --TICK="$full" --GROW="$full" < "$cmd" >> "$log" 2>&1
		fi
		exec ./blackbox-console --N="$n" --ROUNDS="$ROUNDS" --GCROUNDS="$GCROUNDS" --RALLYMS="$RALLYMS" \
			--SAVE="$big" --HEAPQ="$big" --TICK="$full" --GROW="$full" < "$cmd" >> "$log" 2>&1
	) &
	PID=$!
	t0=$SECONDS; RESULT=""; peak=0
	while kill -0 "$PID" 2>/dev/null; do
		r=$(status_mb "$PID" VmHWM); r=${r:-0}
		[ "$r" -gt "$peak" ] && peak=$r
		r=$(status_mb "$PID" VmRSS); r=${r:-0}
		if [ "$r" -gt $((mem - 100)) ]; then
			say "процесс $PID занял $r МБ при оценке $mem МБ — снят"; stop_step; RESULT=rss; break
		fi
		if [ $((SECONDS - t0)) -ge "$STEP_TMO" ]; then stop_step; RESULT=timeout; break; fi
		sleep 0.1
	done
	rc=0
	if [ -z "$RESULT" ]; then wait "$PID" 2>/dev/null; rc=$?; PID=""; fi
	grep -a '^STRESS ' "$log" | sed "s/\$/ run=$run gc=1/" >> "$OUT"
	if [ -z "$RESULT" ]; then
		if grep -aq 'phase=done ok=1' "$log"; then RESULT=done; else RESULT=fail; fi
	fi
	emit "STRESS mode=dense n=$n phase=verdict result=$RESULT code=$rc sec=$((SECONDS - t0)) memMb=$mem peakRssMb=$peak run=$run gc=1"
	if [ "$RESULT" = done ]; then
		[ "$KEEP" = 0 ] && rm -f "$log"
	else
		grep -a 'TRAP\|stop=\|phase=check' "$log" | head -5 >&2
	fi
	return 0
}

if [ "$QUICK" = 1 ]; then
	ROUNDS=1; GCROUNDS=5; RALLYMS=300; L="100000 1000000"
else
	ROUNDS=3; GCROUNDS=10; RALLYMS=1000; L="1000000 10000000 100000000"
fi
[ -n "$LADDER" ] && L=$LADDER

say "повторов ступени $REPEATS, предел $LIMIT МБ, резерв машине $RESERVE МБ, MemAvailable $(avail_mb) МБ, область systemd: $SCOPE, load average $(cut -d' ' -f1-3 /proc/loadavg)"
emit "STRESS mode=dense n=0 phase=machine load1=$(cut -d' ' -f1 /proc/loadavg | tr -d .) availMb=$(avail_mb) run=0 gc=1"

for n in $L; do
	stopped=0
	for run in $(seq 1 "$REPEATS"); do
		step "$n" "$run"
		case "$RESULT" in
			done) ;;
			skip) stopped=1; break;;
			*) FAILED=1; stopped=1;;	# ступень отказа тоже идёт все повторы
		esac
	done
	[ "$stopped" = 1 ] && break
done
say "load average в конце: $(cut -d' ' -f1-3 /proc/loadavg)"

# --- сводка: наименьшее и наибольшее по повторам ----------------------------------------

echo "stress: сводка (наименьшее..наибольшее по повторам), полные строки — $OUT"
awk '
	/^STRESS / {
		n = ""; ph = ""
		for (i = 2; i <= NF; i++) {
			split($i, kv, "="); k = kv[1]; v = kv[2]
			if (k == "n") n = v; else if (k == "phase") ph = v
		}
		id = "dense n=" n " " ph
		if (!(id in seen)) { seen[id] = 1; order[++cnt] = id }
		for (i = 2; i <= NF; i++) {
			split($i, kv, "="); k = kv[1]; v = kv[2]
			if (k == "mode" || k == "n" || k == "phase" || k == "gc" || k == "run") continue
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
