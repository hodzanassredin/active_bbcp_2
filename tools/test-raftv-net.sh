#!/bin/bash
# Сетевой сценарий Raft на ядре ActorV (ADR 0096): узлы и клиенты — отдельные процессы blackbox-console
# (Raft_devVNet) в своём сетевом пространстве, провод — RaftVNodeTcp.
#
#   tools/test-raftv-net.sh                 # 3 узла службы состава, 3 журнала, 2 участника, 2 клиента журнала
#   tools/test-raftv-net.sh --batches 20 --keep
#   tools/test-raftv-net.sh --tls           # провод — TLS 1.3 (ActorVTls, ADR 0100; сертификаты tools/vtls-certs.sh)
#   tools/test-raftv-net.sh --tls --cnsa    # то же в режиме CNSA (сертификаты P-384)
#   tools/test-raftv-net.sh --tls --mut certswap|stolenkey   # порча: у L1 сертификат L0 / чужой ключ (ожидается FAIL)
#
# Сценарий:
# 1) поднимаются M0..M2 (служба состава) и L0..L2 (служба журнала), у каждой выбирается лидер;
# 2) участники P0 и P1 из своих процессов вступают и видят друг друга живыми;
#    клиент журнала J0 дописывает BATCHES пачек (пачка 3–5 КБ — кусками по телу команды);
# 3) kill -9 лидеров обеих служб; J0 дописывает ещё BATCHES пачек; участники продолжают видеть список;
# 4) kill -9 P1: его аренда кончается, P0 (живой с наименьшим именем) шлёт Purge, P0 видит одну запись;
# 5) новый клиент J1 читает журнал: 2 * BATCHES пачек, содержимое сходится; трапов нет.
# Перед прогоном — tools/build64.sh (ядро active).
set -u
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

BATCHES=10; KEEP=0; TLS=0; CNSA=0; MUT=; BASE=7400; LBASE=7410; N=3
while [ $# -gt 0 ]; do
	case "$1" in
		--batches) BATCHES=$2; shift 2;;
		--keep) KEEP=1; shift;;
		--tls) TLS=1; shift;;
		--cnsa) CNSA=1; shift;;
		--mut) MUT=$2; shift 2;;
		*) echo "test-raftv-net: неизвестный ключ $1" >&2; exit 2;;
	esac
done

if [ -z "${RV_IN_NS:-}" ]; then
	exec unshare -rn env RV_IN_NS=1 "$0" --batches "$BATCHES" $([ "$KEEP" = 1 ] && echo --keep) \
		$([ "$TLS" = 1 ] && echo --tls) $([ "$CNSA" = 1 ] && echo --cnsa) $([ -n "$MUT" ] && echo --mut "$MUT")
fi
ip link set lo up 2>/dev/null || true

MODS="ActorV ActorVGrain ActorVRemind ActorVHash ActorVNet RaftCore RaftSm RaftStorage ActorVSec RaftVNode RaftVNodeTcp RaftVMembers RaftVLog ActorVTls Raft_devVNet"
"$BB/tools/go64.sh" $MODS > /tmp/raftv-net-compile.log 2>&1 || { tail -20 /tmp/raftv-net-compile.log; exit 1; }

work=$(mktemp -d "${TMPDIR:-/tmp}/raftv-net.XXXXXX")
declare -A pid
cleanup() { for p in "${pid[@]}"; do kill -9 "$p" 2>/dev/null; done; [ "$KEEP" = 1 ] && echo "каталог: $work" || rm -rf "$work"; }
trap cleanup EXIT

EXTRA=""
if [ "$TLS" = 1 ]; then
	c=""; [ "$CNSA" = 1 ] && c=--cnsa
	sh "$BB/tools/vtls-certs.sh" $c "$work/certs" M0 M1 M2 L0 L1 L2 P0 P1 J0 J1 >"$work/certs.log" 2>&1 \
		|| { echo "FAIL raftv-net: сертификаты не выданы"; cat "$work/certs.log"; exit 1; }
	EXTRA="--TLS=1 --CERTDIR=$work/certs"; [ "$CNSA" = 1 ] && EXTRA="$EXTRA --CNSA=1"
	case "$MUT" in
		certswap) cp "$work/certs/L0.pem" "$work/certs/L1.pem"; cp "$work/certs/L0.key" "$work/certs/L1.key";;
		stolenkey) cp "$work/certs/stolen-L1.key" "$work/certs/L1.key";;
		"") ;;
		*) echo "test-raftv-net: --mut certswap|stolenkey" >&2; exit 2;;
	esac
elif [ -n "$MUT" ]; then echo "test-raftv-net: --mut — только с --tls" >&2; exit 2
fi

wait_for() {	# файл, предел в сотых долях секунды
	local i; for ((i = 0; i < $2; i++)); do [ -f "$1" ] && return 0; sleep 0.01; done; return 1
}
wait_val() {	# файл, ожидаемое содержимое, предел в сотых
	local i; for ((i = 0; i < $3; i++)); do [ "$(cat "$1" 2>/dev/null)" = "$2" ] && return 0; sleep 0.01; done; return 1
}
fail() { echo "FAIL raftv-net: $*"; for f in "$work"/log-*; do echo "== $f"; tail -15 "$f"; done; exit 1; }

launch() {	# роль, номер
	echo "Raft_devVNet.Run" > "$work/cmd-$1"
	( cd "$INSTALL" && exec env LD_LIBRARY_PATH="$INSTALL" ./blackbox-console --DIR="$work" --ROLE="$1" --IDX="$2" \
		--N="$N" --BASE="$BASE" --LBASE="$LBASE" --BATCHES="$BATCHES" $EXTRA \
		< "$work/cmd-$1" > "$work/log-$1.txt" 2>&1 ) &
	pid[$1]=$!
}
stop() {	# роль: kill -9 без сообщения оболочки «Killed»
	kill -9 "${pid[$1]}" 2>/dev/null; wait "${pid[$1]}" 2>/dev/null; unset "pid[$1]"
}
leader() {	# префикс службы: роль лидера или пусто
	local i; for ((i = 0; i < N; i++)); do [ "$(cat "$work/$1$i.st" 2>/dev/null)" = 1 ] && [ -n "${pid[$1$i]:-}" ] && { echo "$1$i"; return; }; done
}
wait_leader() {
	local i l; for ((i = 0; i < 1000; i++)); do l=$(leader "$1"); [ -n "$l" ] && { echo "$l"; return 0; }; sleep 0.01; done; return 1
}

for ((i = 0; i < N; i++)); do launch "M$i" $i; launch "L$i" $i; done
for ((i = 0; i < N; i++)); do
	wait_for "$work/M$i.ready" 3000 || fail "M$i не поднялся"; wait_for "$work/L$i.ready" 3000 || fail "L$i не поднялся"
done
ml=$(wait_leader M) || fail "служба состава без лидера"
ll=$(wait_leader L) || fail "служба журнала без лидера"
echo "raftv-net: лидеры $ml и $ll"

launch P0 0; launch P1 1; launch J0 0
wait_for "$work/J0.ready" 3000 || fail "J0 не поднялся"
wait_val "$work/P0.list" "2 2" 3000 || fail "P0 не видит двоих живыми: $(cat "$work/P0.list" 2>/dev/null)"
wait_val "$work/P1.list" "2 2" 3000 || fail "P1 не видит двоих живыми"
echo "raftv-net: участники из других процессов вступили"

touch "$work/phase1"
wait_for "$work/J0.done1" 6000 || fail "J0: первая фаза не кончилась"
read s1 a1 < "$work/J0.done1"; [ "$s1" = "$BATCHES" ] || fail "J0: первая фаза $s1 $a1"
echo "raftv-net: дописано $s1 пачек"

stop "$ml"; stop "$ll"
echo "raftv-net: убиты лидеры $ml и $ll"
touch "$work/phase2"
wait_for "$work/J0.done2" 6000 || fail "J0: вторая фаза не кончилась"
read s2 a2 < "$work/J0.done2"; [ "$s2" = $((2 * BATCHES)) ] || fail "J0: вторая фаза $s2 $a2"
nl=$(wait_leader M) || fail "служба состава без нового лидера"
echo "raftv-net: после падения лидеров дописано до $s2, новый лидер состава $nl"

stop P1
wait_val "$work/P0.list" "1 1" 6000 || fail "P0: запись убитого P1 не убрана: $(cat "$work/P0.list" 2>/dev/null)"
read pg _ < "$work/P0.purges"; [ "$pg" -gt 0 ] || fail "P0 не слал Purge"
echo "raftv-net: убитый участник убран (Purge от P0: $pg)"

launch J1 1; wait_for "$work/J1.ready" 3000 || fail "J1 не поднялся"
touch "$work/read"
wait_for "$work/J1.read" 6000 || fail "J1: чтение не кончилось"
read rn rb < "$work/J1.read"
[ "$rn" = $((2 * BATCHES)) ] || fail "J1 прочёл $rn пачек из $((2 * BATCHES))"
[ "$rb" = 0 ] || fail "J1: не сошлось $rb байт"
echo "raftv-net: новый клиент прочёл $rn пачек, содержимое сходится"

if [ "$TLS" = 1 ]; then
	touch "$work/stop"
	for r in "${!pid[@]}"; do wait_for "$work/$r.done" 500; done
	for r in M0 M1 M2 L0 L1 L2 P0 J0; do
		[ -s "$work/$r.tls" ] || continue
		read rd fl < "$work/$r.tls"
		[ "$fl" = 0 ] || fail "$r: отвергнуто каналов TLS: $fl"
		[ "$rd" -gt 0 ] || fail "$r: нет проверенных каналов TLS"
	done
	echo "raftv-net: каналы TLS проверены у всех, отвергнутых нет"
fi
grep -l "TRAP" "$work"/log-* >/dev/null 2>&1 && fail "трап"
touch "$work/stop"
for r in "${!pid[@]}"; do wait_for "$work/$r.done" 500; done
echo "PASS raftv-net"
