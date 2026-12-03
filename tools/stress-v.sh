#!/bin/bash
# Стресс-тест ядра местных акторов ActorV (опытный модуль): сколько акторов
# создаётся, байт на актор, пауза сборки мусора при их числе, письма,
# запрос-ответ, таймеры. Ступень — свой процесс blackbox-console с командой
# Actor_devVStress.Run (фазы — в описании модуля).
#
#   tools/stress-v.sh --quick              # до 30 с: 100 тысяч и миллион, миллион с указателями
#   tools/stress-v.sh                      # 1, 10, 100 миллионов + миллион с указателями, три повтора
#   tools/stress-v.sh --ladder "1000000"   # свои ступени (без указателей)
#   tools/stress-v.sh --ptr-ladder "1000000 10000000"   # ступени вида с указателями
#   tools/stress-v.sh --repeats 1 --limit-mb 24000 --reserve-mb 20000 --out файл --keep
#
# Оценка памяти ступени: 200 байт на актор и 500 МБ (40 заголовок ячейки,
# 16 состояние, 64 блок письма при «письме каждому», 16 таблица адресов
# теста). Строки: "STRESS mode=v|vptr n=… phase=… ключ=значение …" в --out
# (иначе .work/stress/v.txt); в конце сводка по повторам. Код 0 — все
# ступени дошли до phase=done ok=1 или пропущены по памяти.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

QUICK=0
LADDER=""
PLADDER=""
REPEATS=""
LIMIT=24000
RESERVE=20000
OUT=""
KEEP=0
STEP_TMO=1200

while [ $# -gt 0 ]; do
	case "$1" in
		--quick) QUICK=1; shift;;
		--ladder) LADDER="${2:-}"; shift 2;;
		--ptr-ladder) PLADDER="${2:-}"; shift 2;;
		--repeats) REPEATS="${2:-3}"; shift 2;;
		--limit-mb) LIMIT="${2:-24000}"; shift 2;;
		--reserve-mb) RESERVE="${2:-20000}"; shift 2;;
		--out) OUT="${2:-}"; shift 2;;
		--keep) KEEP=1; shift;;
		--timeout) STEP_TMO="${2:-1200}"; shift 2;;
		-h|--help) sed -n '2,19p' "$0"; exit 0;;
		*) echo "stress-v: неизвестный ключ $1" >&2; exit 2;;
	esac
done
if [ -z "$REPEATS" ]; then if [ "$QUICK" = 1 ]; then REPEATS=1; else REPEATS=3; fi; fi
WORK="$BB/.work/stress"
[ -n "$OUT" ] || OUT="$WORK/v.txt"

[ -x "$INTERP" ] || { echo "stress-v: нет $INTERP — соберите tools/build64.sh" >&2; exit 2; }
mkdir -p "$WORK" "$(dirname "$OUT")" || exit 1
pass=0
while [ "$pass" -lt 3 ]; do
	pass=$((pass + 1))
	if "$BB/tools/go64.sh" ActorV UnitAssert Actor_devVStressUtil Actor_devVStress >"$WORK/v-compile.log" 2>&1; then break; fi
	if [ "$pass" -eq 3 ]; then
		echo "stress-v: компиляция не удалась:" >&2; tail -40 "$WORK/v-compile.log" >&2; exit 1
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

# step N ПОВТОР PTR — одна ступень в одном процессе; RESULT — done, fail, timeout, rss, skip.
step() {
	local n=$1 run=$2 ptr=$3 mem log cmd t0 r peak rc mode per
	mode=v; per=200; [ "$ptr" = 1 ] && { mode=vptr; per=200; }
	mem=$(( n * per / 1048576 + 500 ))
	if [ "$mem" -gt "$LIMIT" ] || [ $(( $(avail_mb) - mem )) -lt "$RESERVE" ]; then
		emit "STRESS mode=$mode n=$n phase=verdict result=skip needMb=$mem availMb=$(avail_mb) limitMb=$LIMIT run=$run gc=1"
		RESULT=skip; return 0
	fi
	log="$WORK/step-$mode-$n-$run.log"; cmd="$WORK/cmd-v"
	: > "$log"; echo 'Actor_devVStress.Run' > "$cmd"
	(
		cd "$INSTALL" || exit 1
		export LD_LIBRARY_PATH="$INSTALL"
		set -- --N="$n" --PTR="$ptr" --ROUNDS="$ROUNDS" --GCROUNDS="$GCROUNDS" --RALLYMS="$RALLYMS"
		if [ "$SCOPE" = 1 ]; then
			exec systemd-run --user --scope -q -p "MemoryMax=${mem}M" -p MemorySwapMax=0 \
				./blackbox-console "$@" < "$cmd" >> "$log" 2>&1
		fi
		exec ./blackbox-console "$@" < "$cmd" >> "$log" 2>&1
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
	emit "STRESS mode=$mode n=$n phase=verdict result=$RESULT code=$rc sec=$((SECONDS - t0)) memMb=$mem peakRssMb=$peak run=$run gc=1"
	if [ "$RESULT" = done ]; then
		[ "$KEEP" = 0 ] && rm -f "$log"
	else
		grep -a 'TRAP\|stop=\|phase=check\|ok=0' "$log" | head -5 >&2
	fi
	return 0
}

if [ "$QUICK" = 1 ]; then
	ROUNDS=1; GCROUNDS=3; RALLYMS=200; L="100000 1000000"; PL="1000000"
else
	ROUNDS=3; GCROUNDS=10; RALLYMS=1000; L="1000000 10000000 100000000"; PL="1000000"
fi
[ -n "$LADDER" ] && L=$LADDER
[ -n "$PLADDER" ] && PL=$PLADDER

say "повторов ступени $REPEATS, предел $LIMIT МБ, резерв машине $RESERVE МБ, MemAvailable $(avail_mb) МБ, область systemd: $SCOPE, load average $(cut -d' ' -f1-3 /proc/loadavg)"
emit "STRESS mode=v n=0 phase=machine load1=$(cut -d' ' -f1 /proc/loadavg | tr -d .) availMb=$(avail_mb) run=0 gc=1"

ladder() {
	local ptr=$1; shift
	for n in "$@"; do
		stopped=0
		for run in $(seq 1 "$REPEATS"); do
			step "$n" "$run" "$ptr"
			case "$RESULT" in
				done) ;;
				skip) stopped=1; break;;
				*) FAILED=1; stopped=1;;
			esac
		done
		[ "$stopped" = 1 ] && break
	done
}
ladder 0 $L
ladder 1 $PL
say "load average в конце: $(cut -d' ' -f1-3 /proc/loadavg)"

# --- сводка: наименьшее и наибольшее по повторам ----------------------------------------

echo "stress: сводка (наименьшее..наибольшее по повторам), полные строки — $OUT"
awk '
	/^STRESS / {
		n = ""; ph = ""; md = ""
		for (i = 2; i <= NF; i++) {
			split($i, kv, "="); k = kv[1]; v = kv[2]
			if (k == "n") n = v; else if (k == "phase") ph = v; else if (k == "mode") md = v
		}
		id = md " n=" n " " ph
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
