#!/bin/bash
# Замер журнала пачками ActorVGrain (Actor_devVGrainLog.Bench): записей в
# секунду, писем в секунду, акторов на запись, подъём из журнала.
# Ступень — свой процесс; журналы file, kv, raft и основа none.
#
#   tools/stress-vjournal.sh                         # 1 и 10 млн, все журналы, три повтора
#   tools/stress-vjournal.sh --ladder 1000000 --logs "file" --repeats 1 --batch 100000
#
# Строки "STRESS mode=vjournal …" — в .work/stress/vjournal.txt. Файлы
# журналов — в каталоге установки (не tmpfs: fsync настоящий).
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

LADDER="1000000 10000000"; LOGS="none file kv raft"; REPEATS=3; BATCH=100000; ROUNDS=3
OUT="$BB/.work/stress/vjournal.txt"
while [ $# -gt 0 ]; do
	case "$1" in
		--ladder) LADDER=$2; shift 2;;
		--logs) LOGS=$2; shift 2;;
		--repeats) REPEATS=$2; shift 2;;
		--batch) BATCH=$2; shift 2;;
		--rounds) ROUNDS=$2; shift 2;;
		--out) OUT=$2; shift 2;;
		-h|--help) sed -n '2,10p' "$0"; exit 0;;
		*) echo "stress-vjournal: неизвестный ключ $1" >&2; exit 2;;
	esac
done
mkdir -p "$(dirname "$OUT")"
"$BB/tools/go64.sh" ActorV ActorVGrain ActorJournal ActorVJournal KvPages KvStore KvFault KvLin KvTree KvDb \
	ActorKvJournal RaftCore RaftStorage RaftKvStorage Actor_devVStressUtil Actor_devVGrainLog >/dev/null 2>&1 \
	|| { echo "stress-vjournal: компиляция не удалась" >&2; exit 1; }
: > "$OUT"
FAILED=0
for n in $LADDER; do
	for lg in $LOGS; do
		for run in $(seq 1 "$REPEATS"); do
			log="$BB/.work/stress/vjournal-$lg-$n-$run.log"
			echo 'Actor_devVGrainLog.Bench' > "$BB/.work/stress/cmd-vjournal"
			( cd "$INSTALL" && export LD_LIBRARY_PATH="$INSTALL" && timeout 1800 ./blackbox-console --N="$n" --LOG="$lg" \
				--BATCH="$BATCH" --ROUNDS="$ROUNDS" < "$BB/.work/stress/cmd-vjournal" > "$log" 2>&1 )
			grep -a '^STRESS ' "$log" | sed "s/\$/ run=$run/" | tee -a "$OUT" | grep -E 'phase=(jwsum|rec|done)'
			grep -aq 'phase=done ok=1' "$log" || { FAILED=1; grep -a 'TRAP' "$log" | head -3; }
			rm -f "$INSTALL"/vjournal-*.db "$INSTALL"/vjournal-bench.log
		done
	done
done
[ "$FAILED" = 0 ]
