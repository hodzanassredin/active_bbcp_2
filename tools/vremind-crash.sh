#!/bin/bash
# Напоминания ActorVRemind переживают kill -9.
# Работник Actor_devVRemindStress.Crash: первый запуск регистрирует KEYS
# разовых напоминаний (срок DELAY + 0..999 мс) и периодические каждому
# десятому ключу, пишет "REG n"; каждый запуск пишет "UP" и крутит Fire;
# обработчик на письмо пишет "F ключ номер". Сценарий убивает работника
# kill -9 в случайный момент (до сроков и посреди срабатывания) KILLS раз,
# последний запуск ждёт до 30 с. Требование: каждое разовое напоминание
# пришло хотя бы раз (повторы допустимы — «хотя бы раз»), периодические
# приходили и после последнего подъёма.
#
#   tools/vremind-crash.sh                       # 10 000 ключей, 6 убийств
#   tools/vremind-crash.sh --keys 100000 --kills 10 --delay 4000
#
# Код 0 — все разовые пришли. Файлы — в .work/vremind-crash (не tmpfs).
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

KEYS=10000; KILLS=6; DELAY=3000
while [ $# -gt 0 ]; do
	case "$1" in
		--keys) KEYS=$2; shift 2;;
		--kills) KILLS=$2; shift 2;;
		--delay) DELAY=$2; shift 2;;
		-h|--help) sed -n '2,15p' "$0"; exit 0;;
		*) echo "vremind-crash: неизвестный ключ $1" >&2; exit 2;;
	esac
done
[ -x "$INTERP" ] || { echo "vremind-crash: нет $INTERP" >&2; exit 2; }
"$BB/tools/go64.sh" ActorV ActorVGrain ActorJournal ActorVJournal ActorVRemind Actor_devThreadsLibc \
	Actor_devVRemindStress >/dev/null 2>&1 || { echo "vremind-crash: компиляция не удалась" >&2; exit 1; }
W="$BB/.work/vremind-crash"; rm -rf "$W"; mkdir -p "$W"
STATUS="$W/status"; : > "$STATUS"
PID=""
trap '[ -n "$PID" ] && kill -9 $PID 2>/dev/null' EXIT

launch() {	# first
	echo 'Actor_devVRemindStress.Crash' > "$W/cmd"
	( cd "$W" && export LD_LIBRARY_PATH="$INSTALL" && exec "$INSTALL/blackbox-console" --KEYS="$KEYS" --DELAY="$DELAY" \
		--FIRST="$1" --STATUS="$STATUS" < "$W/cmd" >> "$W/run.log" 2>&1 ) &
	PID=$!
	local n0=$2 i
	for i in $(seq 1 600); do [ "$(grep -c '^UP' "$STATUS")" -gt "$n0" ] && return 0; sleep 0.1; done
	echo "vremind-crash: работник не поднялся"; tail -20 "$W/run.log"; exit 1
}
oneshots() { grep '^F [0-9]* 1$' "$STATUS" | sort -u | wc -l; }

launch 1 0
grep -q '^REG' "$STATUS" || { echo "vremind-crash: нет REG"; exit 1; }
for i in $(seq 1 "$KILLS"); do
	sleep "$(awk -v s=$RANDOM -v d="$DELAY" 'BEGIN { srand(s); printf "%.2f", 0.2 + rand() * (d / 1000.0 + 0.8) / 2 }')"
	kill -9 "$PID"; wait "$PID" 2>/dev/null; PID=""
	echo "убийство $i: разовых пришло $(oneshots) из $KEYS, писем всего $(grep -c '^F ' "$STATUS")"
	launch 0 "$i"
done
p0=$(grep -c '^F [0-9]* 2$' "$STATUS")
for _ in $(seq 1 300); do [ "$(oneshots)" -ge "$KEYS" ] && break; sleep 0.1; done
sleep 2
kill -9 "$PID" 2>/dev/null; wait "$PID" 2>/dev/null; PID=""
got=$(oneshots); total=$(grep -c '^F [0-9]* 1$' "$STATUS"); p1=$(grep -c '^F [0-9]* 2$' "$STATUS")
echo "vremind-crash: убийств $KILLS, ключей $KEYS, разовых пришло $got (писем $total, повторов $((total - got))), периодических после последнего подъёма $((p1 - p0))"
[ "$got" -eq "$KEYS" ] && [ $((p1 - p0)) -gt 0 ]
