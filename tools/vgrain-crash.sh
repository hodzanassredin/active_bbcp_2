#!/bin/bash
# Проверка журнала пачками ActorVGrain убийством процесса (kill -9).
# Работник Actor_devVGrainLog.Crash пишет проходы (письмо каждому ключу,
# Flush) и после каждого подтверждённого Flush — строку "C p" в файл
# состояния. Сценарий убивает его в случайный момент, запускает снова и
# требует: после подъёма (Recover) у всех ключей одно число проходов q,
# сумма сходится и CONF <= q <= CONF + 1 (CONF — последний подтверждённый).
#
#   tools/vgrain-crash.sh                 # 20 убийств, 10 000 ключей
#   tools/vgrain-crash.sh --kills 50 --keys 100000
#
# Код 0 — все подъёмы ok=1. Файлы — в .work/vgrain-crash (не tmpfs).
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

KILLS=20; KEYS=10000
while [ $# -gt 0 ]; do
	case "$1" in
		--kills) KILLS=$2; shift 2;;
		--keys) KEYS=$2; shift 2;;
		-h|--help) sed -n '2,13p' "$0"; exit 0;;
		*) echo "vgrain-crash: неизвестный ключ $1" >&2; exit 2;;
	esac
done
[ -x "$INTERP" ] || { echo "vgrain-crash: нет $INTERP" >&2; exit 2; }
"$BB/tools/go64.sh" ActorV ActorVGrain ActorJournal ActorVJournal KvPages KvStore KvFault KvLin KvTree KvDb \
	ActorKvJournal RaftCore RaftStorage RaftKvStorage Actor_devVStressUtil Actor_devVGrainLog >/dev/null 2>&1 \
	|| { echo "vgrain-crash: компиляция не удалась" >&2; exit 1; }
W="$BB/.work/vgrain-crash"; rm -rf "$W"; mkdir -p "$W"
STATUS="$W/status"; : > "$STATUS"
PID=""
trap '[ -n "$PID" ] && kill -9 $PID 2>/dev/null' EXIT

conf=0; fails=0; i=0
while [ "$i" -le "$KILLS" ]; do
	echo 'Actor_devVGrainLog.Crash' > "$W/cmd"
	( cd "$W" && export LD_LIBRARY_PATH="$INSTALL" && exec "$INSTALL/blackbox-console" --KEYS="$KEYS" --CONF="$conf" \
		--STATUS="$STATUS" < "$W/cmd" >> "$W/run.log" 2>&1 ) &
	PID=$!
	# ждём строку подъёма
	n0=$(grep -c '^R ' "$STATUS")
	for _ in $(seq 1 600); do [ "$(grep -c '^R ' "$STATUS")" -gt "$n0" ] && break; sleep 0.1; done
	line=$(grep '^R ' "$STATUS" | tail -1)
	echo "запуск $i: $line"
	case "$line" in *ok=1*) ;; *) fails=$((fails + 1));; esac
	[ "$i" -eq "$KILLS" ] && break
	sleep "$(awk -v s=$RANDOM 'BEGIN { srand(s); printf "%.2f", 0.3 + rand() * 1.5 }')"
	kill -9 "$PID"; wait "$PID" 2>/dev/null; PID=""
	c=$(grep '^C ' "$STATUS" | tail -1 | cut -d' ' -f2)
	[ -n "$c" ] && conf=$c
	i=$((i + 1))
done
kill -9 "$PID" 2>/dev/null; wait "$PID" 2>/dev/null; PID=""
echo "vgrain-crash: убийств $KILLS, ключей $KEYS, неудачных подъёмов $fails, последний подтверждённый проход $conf"
[ "$fails" -eq 0 ]
