#!/bin/bash
# Замер напоминаний ActorVRemind (Actor_devVRemindStress.Bench): регистраций
# в секунду, байт хранилища на напоминание, входов в памяти, опоздание
# писем от срока, писем в секунду. Ступень — свой процесс.
#
#   tools/stress-vremind.sh                              # 100 тыс. и 1 млн, mem и file
#   tools/stress-vremind.sh --ladder 1000000 --stores file --spread 10000
#   tools/stress-vremind.sh --ladder 10000000 --stores mem --spread 86400000   # сутки: только регистрация и память
#
# Строки "STRESS mode=vremind …" — в .work/stress/vremind.txt. Файл
# хранилища — в каталоге установки (не tmpfs).
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

LADDER="100000 1000000"; STORES="mem file"; SPREAD=10000; BUCKET=1000; AHEAD=2
OUT="$BB/.work/stress/vremind.txt"
while [ $# -gt 0 ]; do
	case "$1" in
		--ladder) LADDER=$2; shift 2;;
		--stores) STORES=$2; shift 2;;
		--spread) SPREAD=$2; shift 2;;
		--bucket) BUCKET=$2; shift 2;;
		--ahead) AHEAD=$2; shift 2;;
		--out) OUT=$2; shift 2;;
		-h|--help) sed -n '2,11p' "$0"; exit 0;;
		*) echo "stress-vremind: неизвестный ключ $1" >&2; exit 2;;
	esac
done
mkdir -p "$(dirname "$OUT")"
"$BB/tools/go64.sh" ActorV ActorVGrain ActorJournal ActorVJournal ActorVRemind Actor_devThreadsLibc \
	Actor_devVRemindStress >/dev/null 2>&1 || { echo "stress-vremind: компиляция не удалась" >&2; exit 1; }
: > "$OUT"
FAILED=0
for n in $LADDER; do
	for st in $STORES; do
		log="$BB/.work/stress/vremind-$st-$n.log"
		echo 'Actor_devVRemindStress.Bench' > "$BB/.work/stress/cmd-vremind"
		( cd "$INSTALL" && export LD_LIBRARY_PATH="$INSTALL" && timeout 3600 ./blackbox-console --N="$n" --STORE="$st" \
			--SPREAD="$SPREAD" --BUCKET="$BUCKET" --AHEAD="$AHEAD" < "$BB/.work/stress/cmd-vremind" > "$log" 2>&1 )
		grep '^STRESS' "$log" | tee -a "$OUT"
		grep -q 'TRAP' "$log" && { echo "stress-vremind: трап, см. $log"; FAILED=1; }
	done
done
exit $FAILED
