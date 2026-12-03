#!/bin/bash
# Стресс-тест муравьёв на виртуальных акторах (Actor_devVAntsStress):
# сколько муравьёв-акторов ActorVGrain держит процесс под пределом памяти.
# Ступень — свой процесс blackbox-console; описание фаз — в модуле.
#
#   tools/stress-vants.sh --quick                     # секунды: 1 млн в памяти, 3 млн с выгрузкой
#   tools/stress-vants.sh                             # серия под 24 ГБ (ниже)
#   tools/stress-vants.sh --limit-mb 40000 --reserve-mb 10000 --out файл
#   tools/stress-vants.sh --mem "1000000 10000000" --disk "" --repeats 1
#
# Серия: режим mem (все муравьи в памяти) — ступени --mem, последняя
# ступень "max" — создавать, пока пускает мягкий предел; режим disk
# (FileStore на диске, в памяти доля --active) — ступени --disk, "max" —
# до предела. Ступень повторяется --repeats раз, ступень max — --top-repeats.
# Предел: процесс в области systemd с MemoryMax=--limit-mb (если область
# доступна), сторож по VmRSS снимает процесс у предела, внутри теста
# мягкий предел (--limit-mb минус 1500 МБ) останавливает создание муравьёв
# раньше — ступень кончается stop=limit, а не OOM. Ступень не начинается,
# если после неё машине осталось бы меньше --reserve-mb.
#
# Строки "STRESS mode=vants-… n=… phase=… ключ=значение …" — в --out (иначе
# .work/stress/vants.txt); в конце сводка по повторам. Код 0 — все ступени
# дошли до phase=done ok=1 или пропущены по памяти.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

QUICK=0
MEMS="1000000 10000000 30000000 100000000 max"
DISKS="10000000 max"
ACTIVE=10000000
REPEATS=3
TOPREP=1
LIMIT=24000
RESERVE=8000
ROUNDS=3
SIDE=1024
OUT=""
KEEP=0
STEP_TMO=5400

while [ $# -gt 0 ]; do
	case "$1" in
		--quick) QUICK=1; shift;;
		--mem) MEMS="${2:-}"; shift 2;;
		--disk) DISKS="${2:-}"; shift 2;;
		--active) ACTIVE="${2:-10000000}"; shift 2;;
		--repeats) REPEATS="${2:-3}"; shift 2;;
		--top-repeats) TOPREP="${2:-1}"; shift 2;;
		--limit-mb) LIMIT="${2:-24000}"; shift 2;;
		--reserve-mb) RESERVE="${2:-8000}"; shift 2;;
		--rounds) ROUNDS="${2:-3}"; shift 2;;
		--side) SIDE="${2:-1024}"; shift 2;;
		--out) OUT="${2:-}"; shift 2;;
		--keep) KEEP=1; shift;;
		--timeout) STEP_TMO="${2:-5400}"; shift 2;;
		-h|--help) sed -n '2,24p' "$0"; exit 0;;
		*) echo "stress-vants: неизвестный ключ $1" >&2; exit 2;;
	esac
done
if [ "$QUICK" = 1 ]; then MEMS="1000000"; DISKS="3000000"; ACTIVE=1000000; REPEATS=1; ROUNDS=2; fi
SOFT=$((LIMIT - 1500))
WORK="$BB/.work/stress"
[ -n "$OUT" ] || OUT="$WORK/vants.txt"

[ -x "$INTERP" ] || { echo "stress-vants: нет $INTERP — соберите tools/build64.sh" >&2; exit 2; }
mkdir -p "$WORK" "$(dirname "$OUT")" || exit 1
pass=0
while [ "$pass" -lt 3 ]; do
	pass=$((pass + 1))
	if "$BB/tools/go64.sh" ActorV ActorVGrain ActorJournal ActorVJournal UnitAssert Actor_devVStressUtil \
		Actor_devVAnts Actor_devVAntsStress >"$WORK/vants-compile.log" 2>&1; then break; fi
	if [ "$pass" -eq 3 ]; then
		echo "stress-vants: компиляция не удалась:" >&2; tail -40 "$WORK/vants-compile.log" >&2; exit 1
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

stop_step() { [ -n "$PID" ] && { pkill -9 -P "$PID" 2>/dev/null; kill -9 "$PID" 2>/dev/null; wait "$PID" 2>/dev/null; }; PID=""; }
trap 'stop_step; rm -f "$WORK"/vants-store-*.dat' EXIT INT TERM

# step MODE N ПОВТОР — одна ступень; RESULT — done, limit, fail, timeout, rss, skip.
step() {
	local md=$1 n=$2 run=$3 log cmd t0 r peak rc nn store
	if [ $(( $(avail_mb) - LIMIT )) -lt "$RESERVE" ]; then
		emit "STRESS mode=vants-$md n=$n phase=verdict result=skip availMb=$(avail_mb) limitMb=$LIMIT run=$run"
		RESULT=skip; return 0
	fi
	nn=$n; [ "$n" = max ] && nn=2000000000
	log="$WORK/step-vants-$md-$n-$run.log"; cmd="$WORK/cmd-vants"; store="$WORK/vants-store-$$.dat"
	: > "$log"; echo 'Actor_devVAntsStress.Run' > "$cmd"
	(
		cd "$INSTALL" || exit 1
		export LD_LIBRARY_PATH="$INSTALL"
		set -- --MODE="$md" --N="$nn" --ACTIVE="$ACTIVE" --ROUNDS="$ROUNDS" --GCROUNDS=5 \
			--SOFTMB="$SOFT" --SIDE="$SIDE" --STORE="$store" --CHECK=1
		if [ "$SCOPE" = 1 ]; then
			exec systemd-run --user --scope -q -p "MemoryMax=${LIMIT}M" -p MemorySwapMax=0 \
				./blackbox-console "$@" < "$cmd" >> "$log" 2>&1
		fi
		exec ./blackbox-console "$@" < "$cmd" >> "$log" 2>&1
	) &
	PID=$!
	t0=$SECONDS; RESULT=""; peak=0
	while kill -0 "$PID" 2>/dev/null; do
		for p in $PID $(pgrep -P "$PID" 2>/dev/null); do
			r=$(status_mb "$p" VmHWM); r=${r:-0}
			[ "$r" -gt "$peak" ] && peak=$r
			r=$(status_mb "$p" VmRSS); r=${r:-0}
			if [ "$r" -gt $((LIMIT - 100)) ]; then
				say "процесс $p занял $r МБ при пределе $LIMIT МБ — снят"; stop_step; RESULT=rss; break 2
			fi
		done
		if [ $((SECONDS - t0)) -ge "$STEP_TMO" ]; then stop_step; RESULT=timeout; break; fi
		sleep 0.5
	done
	rc=0
	if [ -z "$RESULT" ]; then wait "$PID" 2>/dev/null; rc=$?; PID=""; fi
	rm -f "$store"
	grep -a '^STRESS ' "$log" | sed "s/\$/ run=$run/" >> "$OUT"
	if [ -z "$RESULT" ]; then
		if grep -aq 'phase=done ok=1' "$log"; then
			if grep -aq 'stop=limit' "$log"; then RESULT=limit; else RESULT=done; fi
		else RESULT=fail; fi
	fi
	emit "STRESS mode=vants-$md n=$n phase=verdict result=$RESULT code=$rc sec=$((SECONDS - t0)) peakRssMb=$peak limitMb=$LIMIT softMb=$SOFT load1=$(cut -d' ' -f1 /proc/loadavg) run=$run"
	case "$RESULT" in
		done|limit) [ "$KEEP" = 0 ] && rm -f "$log";;
		*) grep -a 'TRAP\|ok=0' "$log" | head -5 >&2;;
	esac
	return 0
}

say "предел $LIMIT МБ (мягкий $SOFT), резерв машине $RESERVE МБ, MemAvailable $(avail_mb) МБ, область systemd: $SCOPE, load average $(cut -d' ' -f1-3 /proc/loadavg)"
emit "STRESS mode=vants n=0 phase=machine load1=$(cut -d' ' -f1 /proc/loadavg) availMb=$(avail_mb) limitMb=$LIMIT scope=$SCOPE run=0"

ladder() {
	local md=$1 n run reps stopped; shift
	for n in "$@"; do
		stopped=0; reps=$REPEATS; [ "$n" = max ] && reps=$TOPREP
		for run in $(seq 1 "$reps"); do
			step "$md" "$n" "$run"
			case "$RESULT" in
				done) ;;
				limit) stopped=1;;
				skip) stopped=1; break;;
				*) FAILED=1; stopped=1; break;;
			esac
		done
		[ "$stopped" = 1 ] && break
	done
}
[ -n "$MEMS" ] && ladder mem $MEMS
[ -n "$DISKS" ] && ladder disk $DISKS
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
		if (ph == "progress") next
		id = md " n=" n " " ph
		if (!(id in seen)) { seen[id] = 1; order[++cnt] = id }
		for (i = 2; i <= NF; i++) {
			split($i, kv, "="); k = kv[1]; v = kv[2]
			if (k == "mode" || k == "n" || k == "phase" || k == "run") continue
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
