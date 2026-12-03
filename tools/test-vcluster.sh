#!/bin/bash
# Кластер виртуальных акторов ActorVNet по TCP: узлы — отдельные процессы
# blackbox-console (Actor_devVNode) в своём сетевом пространстве.
#
#   tools/test-vcluster.sh                     # 3 узла amd64: письма, вступление, переезд
#   tools/test-vcluster.sh --mixed             # узел N1 — i386 (build/BB32LIN)
#   tools/test-vcluster.sh --nodes 5 --letters 1000000 --keys 100000
#   tools/test-vcluster.sh --keep              # не удалять каталог прогона
#
# Сценарий: узлы N0 .. N(n-2) поднимаются, последний вступает позже.
# 1) N0 шлёт LETTERS писем случайным ключам (KEYS ключей) кластера без
#    последнего узла; каждый узел получает Fin после своих писем; сумма
#    принятых = LETTERS. Время — от команды до последнего Fin: письма/с.
# 2) Вступает последний узел: все Rebalance; ключи его корзин переезжают
#    снимками. Время — от команды до тишины счётчика принятых снимков.
#    До вступления каждый узел ставит разовое напоминание (ActorVRemind,
#    через RDELAY мс) своим ключам из 1..RKEYS; напоминания корзин нового
#    узла переезжают при Rebalance и срабатывают уже там.
# 3) Сверка: ключей всего = числу разных ключей, сумма = LETTERS, ни один
#    ключ не живёт на двух узлах; писем Reminder всего = RKEYS, у нового
#    узла = принятым переездом; трапов нет.
# Перед прогоном — tools/build64.sh (и tools/build32.sh для --mixed).
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

NODES=3; LETTERS=200000; KEYS=20000; MIXED=0; KEEP=0; BASE=7300; RKEYS=10000; RDELAY=6000
while [ $# -gt 0 ]; do
	case "$1" in
		--nodes) NODES=$2; shift 2;;
		--letters) LETTERS=$2; shift 2;;
		--keys) KEYS=$2; shift 2;;
		--rkeys) RKEYS=$2; shift 2;;
		--mixed) MIXED=1; shift;;
		--keep) KEEP=1; shift;;
		*) echo "test-vcluster: неизвестный ключ $1" >&2; exit 2;;
	esac
done

if [ -z "${VC_IN_NS:-}" ]; then
	exec unshare -rn env VC_IN_NS=1 "$0" --nodes "$NODES" --letters "$LETTERS" --keys "$KEYS" --rkeys "$RKEYS" \
		$([ "$MIXED" = 1 ] && echo --mixed) $([ "$KEEP" = 1 ] && echo --keep)
fi
ip link set lo up 2>/dev/null || true
[ "$RKEYS" -gt "$KEYS" ] && RKEYS=$KEYS

I32="${BB32INSTALL:-$BB32DIR}"
MODS="ActorV ActorVGrain ActorVRemind ActorVHash ActorVNet ActorVNetTcp Actor_devVNode"
"$BB/tools/go64.sh" $MODS > /tmp/vcluster-compile.log 2>&1 || { tail -20 /tmp/vcluster-compile.log; exit 1; }
if [ "$MIXED" = 1 ]; then
	[ -x "$I32/blackbox-console" ] || { echo "test-vcluster: нет $I32 — tools/build32.sh" >&2; exit 2; }
	"$BB/tools/compile32.sh" ActorV ActorVGrain ActorVRemind ActorVHash ActorVNet ActorVNetTcp Actor_devVNode > /tmp/vcluster-compile32.log 2>&1 \
		|| { tail -20 /tmp/vcluster-compile32.log; exit 1; }
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/vcluster.XXXXXX")
pids=()
cleanup() { for p in "${pids[@]}"; do kill -9 "$p" 2>/dev/null; done; [ "$KEEP" = 1 ] && echo "каталог: $work" || rm -rf "$work"; }
trap cleanup EXIT

now() { date +%s%N; }
wait_for() {	# файл, предел в сотых долях секунды
	local i; for ((i = 0; i < $2; i++)); do [ -f "$1" ] && return 0; sleep 0.01; done; return 1
}
fail() { echo "FAIL vcluster: $*"; for f in "$work"/log-*; do echo "== $f"; tail -15 "$f"; done; exit 1; }

launch() {	# i
	local inst="$INSTALL"
	[ "$MIXED" = 1 ] && [ "$1" = 1 ] && inst="$I32"
	echo "Actor_devVNode.Run" > "$work/cmd"
	( cd "$inst" && exec env LD_LIBRARY_PATH="$inst" ./blackbox-console --DIR="$work" --ROLE="N$1" --IDX="$1" \
		--N="$NODES" --BASE="$BASE" --LETTERS="$LETTERS" --KEYS="$KEYS" --JOIN=1 --RKEYS="$RKEYS" --RDELAY="$RDELAY" \
		< "$work/cmd" > "$work/log-N$1.txt" 2>&1 ) &
	pids+=($!)
}

last=$((NODES - 1))
for ((i = 0; i < last; i++)); do launch $i; done
for ((i = 0; i < last; i++)); do wait_for "$work/N$i.ready" 3000 || fail "N$i не поднялся"; done

# 1) письма
t0=$(now); touch "$work/send"
for ((i = 0; i < last; i++)); do wait_for "$work/N$i.fin" 12000 || fail "N$i: нет Fin"; done
t1=$(now)
total=0; for ((i = 0; i < last; i++)); do total=$((total + $(cat "$work/N$i.fin"))); done
[ "$total" = "$LETTERS" ] || fail "принято $total писем из $LETTERS"
ms=$(( (t1 - t0) / 1000000 )); [ "$ms" -gt 0 ] || ms=1
remote=$((total - $(cat "$work/N0.fin")))
echo "vcluster: узлов $last, писем $LETTERS за $ms мс: $(( LETTERS * 1000 / ms )) писем/с, из них на другие узлы $remote: $(( remote * 1000 / ms )) писем/с (mixed=$MIXED)"

# 1а) напоминания до вступления
t0=$(now); touch "$work/remind"
rreg=0; for ((i = 0; i < last; i++)); do wait_for "$work/N$i.rreg" 3000 || fail "N$i: нет напоминаний"; rreg=$((rreg + $(cat "$work/N$i.rreg"))); done
[ "$rreg" = "$RKEYS" ] || fail "напоминаний зарегистрировано $rreg из $RKEYS"
echo "vcluster: напоминаний $rreg (срок через $RDELAY мс), регистрация $(( ($(now) - t0) / 1000000 )) мс"

# 2) вступление и переезд
launch $last; wait_for "$work/N$last.ready" 3000 || fail "N$last не поднялся"
t0=$(now); touch "$work/join"
wait_for "$work/N$last.moved" 6000 || fail "N$last: снимков нет"
prev=-1; cur=$(cat "$work/N$last.moved")
while [ "$cur" != "$prev" ]; do prev=$cur; sleep 0.2; cur=$(cat "$work/N$last.moved"); done
t1=$(now)
gave=0; gms=0
for ((i = 0; i < last; i++)); do
	[ -f "$work/N$i.gave" ] && gave=$((gave + $(cat "$work/N$i.gave")))
	[ -f "$work/N$i.gavems" ] && { g=$(cat "$work/N$i.gavems"); [ "$g" -gt "$gms" ] && gms=$g; }
done
echo "vcluster: вступил N$last, переехало ключей $cur (отдано $gave); Rebalance у отдающего до $gms мс, всё — не дольше $(( (t1 - t0) / 1000000 )) мс (опрос 200 мс)"
[ "$cur" = "$gave" ] || fail "отдано $gave, принято $cur"
[ "$cur" -gt 0 ] || fail "ничего не переехало"

# 2а) напоминания: сработали все, переехавшие — на новом узле
rf=0
for _ in $(seq 1 300); do
	rf=0; for ((i = 0; i <= last; i++)); do [ -f "$work/N$i.rfired" ] && rf=$((rf + $(cat "$work/N$i.rfired"))); done
	[ "$rf" -ge "$RKEYS" ] && break; sleep 0.1
done
sleep 0.5
rf=0; for ((i = 0; i <= last; i++)); do [ -f "$work/N$i.rfired" ] && rf=$((rf + $(cat "$work/N$i.rfired"))); done
rin=$(cat "$work/N$last.rin" 2>/dev/null || echo 0); rlast=$(cat "$work/N$last.rfired" 2>/dev/null || echo 0)
echo "vcluster: напоминаний пришло $rf из $RKEYS; переехало на N$last $rin, сработало там $rlast"
[ "$rf" = "$RKEYS" ] || fail "напоминаний пришло $rf из $RKEYS"
[ "$rin" -gt 0 ] || fail "напоминания не переехали"
[ "$rlast" = "$rin" ] || fail "на N$last сработало $rlast, переехало $rin"

# 3) сверка
rm -f "$work/join"; touch "$work/audit"
keys=0; sum=0
for ((i = 0; i <= last; i++)); do
	wait_for "$work/N$i.audit" 6000 || fail "N$i: нет сверки"
	read k s < "$work/N$i.audit"; keys=$((keys + k)); sum=$((sum + s))
done
echo "vcluster: ключей $keys, сумма $sum"
[ "$sum" = "$LETTERS" ] || fail "сумма $sum, а писем $LETTERS"
[ "$keys" -le "$KEYS" ] || fail "ключей $keys больше $KEYS: ключ на двух узлах"
if [ "$MIXED" = 1 ]; then
	# ширины — множество битов: 16 — i386 (4), 256 — amd64 (8)
	w1=$(cat "$work/N1.width" 2>/dev/null || echo 0); w2=$(cat "$work/N$last.width" 2>/dev/null || echo 0)
	[ $(( w1 & 256 )) -ne 0 ] || fail "узел i386 N1 не принял узла amd64 (ширины $w1)"
	[ $(( w2 & 16 )) -ne 0 ] || fail "N$last не принял узла i386 (ширины $w2)"
	echo "vcluster: смешанный кластер: i386 принял amd64 и наоборот"
fi
grep -l "TRAP" "$work"/log-* >/dev/null 2>&1 && fail "трап"
touch "$work/stop"
for ((i = 0; i <= last; i++)); do wait_for "$work/N$i.done" 1000; done
echo "PASS vcluster"
