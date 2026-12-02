#!/bin/bash
# Кластер муравьёв (Actor_devVAntsNet): муравьи — виртуальные акторы
# ActorVGrain на узлах ActorVNet по TCP, ход через границу полосы поля —
# письмо между узлами. Узлы — процессы blackbox-console в своём сетевом
# пространстве (как tools/test-vcluster.sh).
#
#   tools/test-vants-net.sh                       # 3 узла, 30000 муравьёв, 600 ходов
#   tools/test-vants-net.sh --nodes 1             # тот же прогон на одном узле (без писем)
#   tools/test-vants-net.sh --nodes 2 --ants 100000 --rounds 300 --side 1024
#   tools/test-vants-net.sh --mut 0               # порча: ушедший муравей не доходит (ожидается FAIL)
#   tools/test-vants-net.sh --mut 1               # порча: ушедший остаётся живым (ожидается FAIL)
#   tools/test-vants-net.sh --keep
#
# Инвариант: муравьёв живых ровно ANTS (каждый номер один раз: сумма номеров),
# ходов ANTS*ROUNDS и по счётчикам узлов, и по сумме ходов живых муравьёв;
# отправлено писем Arrive = принято; отказов нет; никто не вне полосы своего
# узла; выделений на горячем пути (проходы Pass) нет. Печатает ходов/с
# кластера и писем между узлами в секунду.
# Перед прогоном — tools/build64.sh.
set -u
. "$(dirname "$0")/env.sh"

NODES=3; ANTS=30000; ROUNDS=600; SIDE=512; MUT=-1; KEEP=0; BASE=7500
while [ $# -gt 0 ]; do
	case "$1" in
		--nodes) NODES=$2; shift 2;;
		--ants) ANTS=$2; shift 2;;
		--rounds) ROUNDS=$2; shift 2;;
		--side) SIDE=$2; shift 2;;
		--mut) MUT=$2; shift 2;;
		--keep) KEEP=1; shift;;
		*) echo "test-vants-net: неизвестный ключ $1" >&2; exit 2;;
	esac
done

if [ -z "${VA_IN_NS:-}" ]; then
	exec unshare -rn env VA_IN_NS=1 "$0" --nodes "$NODES" --ants "$ANTS" --rounds "$ROUNDS" --side "$SIDE" \
		--mut "$MUT" $([ "$KEEP" = 1 ] && echo --keep)
fi
ip link set lo up 2>/dev/null || true

MODS="ActorV ActorVGrain ActorVRemind ActorHash ActorGrain ActorVNet ActorVNetTcp Actor_devVAntsNet"
"$BB/tools/go64.sh" $MODS > /tmp/vantsnet-compile.log 2>&1 || { tail -20 /tmp/vantsnet-compile.log; exit 1; }

work=$(mktemp -d "${TMPDIR:-/tmp}/vantsnet.XXXXXX")
pids=()
cleanup() { for p in "${pids[@]}"; do kill -9 "$p" 2>/dev/null; done; [ "$KEEP" = 1 ] && echo "каталог: $work" || rm -rf "$work"; }
trap cleanup EXIT

now() { date +%s%N; }
wait_for() {	# файл, предел в сотых долях секунды
	local i; for ((i = 0; i < $2; i++)); do [ -f "$1" ] && return 0; sleep 0.01; done; return 1
}
fail() { echo "FAIL vants-net: $*"; for f in "$work"/log-*; do echo "== $f"; tail -8 "$f"; done; exit 1; }

echo "Actor_devVAntsNet.Run" > "$work/cmd"
for ((i = 0; i < NODES; i++)); do
	( cd "$INSTALL" && exec env LD_LIBRARY_PATH="$INSTALL" ./blackbox-console --DIR="$work" --ROLE="N$i" --IDX="$i" \
		--N="$NODES" --BASE="$BASE" --ANTS="$ANTS" --ROUNDS="$ROUNDS" --SIDE="$SIDE" --MUT="$MUT" \
		< "$work/cmd" > "$work/log-N$i.txt" 2>&1 ) &
	pids+=($!)
done
for ((i = 0; i < NODES; i++)); do wait_for "$work/N$i.ready" 3000 || fail "N$i не поднялся"; done

want=$((ANTS * ROUNDS))
t0=$(now); touch "$work/go"
prev=-1; same=0
while :; do
	sum=0; for ((i = 0; i < NODES; i++)); do [ -f "$work/N$i.moves" ] && sum=$((sum + $(cat "$work/N$i.moves"))); done
	[ "$sum" -ge "$want" ] && break
	if [ "$sum" = "$prev" ]; then same=$((same + 1)); else same=0; prev=$sum; fi
	[ "$same" -ge 100 ] && break	# 5 с без хода: стоит
	sleep 0.05
done
sleep 0.3
touch "$work/audit"
cnt=0; ids=0; steps=0; got=0; outside=0
mv=0; sent=0; arr=0; ref=0; nh=0; al=0; ms=0
for ((i = 0; i < NODES; i++)); do
	wait_for "$work/N$i.stat" 3000 || fail "N$i: нет итога"
	read c d s g o < "$work/N$i.audit"; cnt=$((cnt + c)); ids=$((ids + d)); steps=$((steps + s)); got=$((got + g)); outside=$((outside + o))
	read a b c2 d2 e f g2 h < "$work/N$i.stat"
	mv=$((mv + a)); sent=$((sent + b)); arr=$((arr + c2)); ref=$((ref + d2)); nh=$((nh + e)); al=$((al + f))
	[ "$g2" -gt "$ms" ] && ms=$g2
done
[ "$ms" -gt 0 ] || ms=1
echo "vants-net: узлов $NODES, муравьёв $ANTS, ходов на муравья $ROUNDS, поле $SIDE x $SIDE"
echo "vants-net: ходов $mv за $ms мс: $(( mv * 1000 / ms )) ходов/с кластера; писем между узлами (Arrive) $sent: $(( sent * 1000 / ms )) писем/с; выделений на проходах $al"
echo "vants-net: живых муравьёв $cnt, сумма номеров $ids, сумма ходов $steps, донесено $got, вне полосы $outside, отказов $ref"
[ "$cnt" = "$ANTS" ] || fail "муравьёв $cnt из $ANTS"
[ "$ids" = "$((ANTS * (ANTS - 1) / 2))" ] || fail "номера муравьёв не по разу (сумма $ids)"
[ "$mv" = "$want" ] || fail "ходов по счётчикам $mv из $want"
[ "$steps" = "$want" ] || fail "ходов у живых муравьёв $steps из $want"
[ "$sent" = "$arr" ] || fail "отправлено писем $sent, принято $arr"
[ "$ref" = 0 ] && [ "$nh" = 0 ] || fail "отказов $ref, без адреса $nh"
[ "$outside" = 0 ] || fail "муравьёв вне полосы узла: $outside"
[ "$al" = 0 ] || fail "выделений на горячем пути: $al"
[ "$NODES" = 1 ] || [ "$sent" -gt 0 ] || fail "через границы писем не было"
grep -l "TRAP" "$work"/log-* >/dev/null 2>&1 && fail "трап"
touch "$work/stop"
for ((i = 0; i < NODES; i++)); do wait_for "$work/N$i.done" 1000; done
echo "PASS vants-net"
