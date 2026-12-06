#!/bin/bash
# Сетевой сценарий Raft на ядре ActorV (ADR 0096): узлы и клиенты — отдельные процессы blackbox-console
# (Raft_devVNet) в своём сетевом пространстве, провод — RaftVNodeTcp.
#
#   tools/test-raftv-net.sh                 # 3 узла службы состава, 3 журнала, 2 участника, 2 клиента журнала
#   tools/test-raftv-net.sh --batches 20 --keep
#   tools/test-raftv-net.sh --tls           # провод — TLS 1.3 (ActorVTls, ADR 0100; сертификаты tools/vtls-certs.sh)
#   tools/test-raftv-net.sh --tls --cnsa    # то же в режиме CNSA (сертификаты P-384)
#   tools/test-raftv-net.sh --tls --mut certswap|stolenkey   # порча: у L1 сертификат L0 / чужой ключ (ожидается FAIL)
#   tools/test-raftv-net.sh --rotate         # смена сертификатов и ключей всех процессов без перезапуска, затем отзыв старых (ADR 0103)
#   tools/test-raftv-net.sh --revoke         # отзыв сертификата P1: остальные рвут с ним связь, P0 убирает его запись
#   tools/test-raftv-net.sh --revoke --crl   # отзыв P1 CRL корня: файл CERTDIR/crl.pem, сигнал (ADR 0111)
#   tools/test-raftv-net.sh --rotate --crl   # старые сертификаты всех процессов отзываются CRL корня
#   tools/test-raftv-net.sh --revoke --ica   # сертификаты от промежуточного центра (в файле лист и центр), CRL выдаёт центр
#   tools/test-raftv-net.sh --revoke --ica --tls --cnsa  # то же с цепочкой P-384 (CNSA)
#   tools/test-raftv-net.sh --ica-node       # P1 — от промежуточного центра, прочие от корня; CRL корня отзывает сам центр (ADR 0118)
#   tools/test-raftv-net.sh --rotate --mut noswap       # порча: новый сертификат не подхвачен (FAIL)
#   tools/test-raftv-net.sh --revoke --mut norevoke     # порча: отзыв не проверяется (FAIL)
#   tools/test-raftv-net.sh --revoke --mut noliverevoke # порча: живое соединение отозванного не рвётся (FAIL)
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
ROTATE=0; REVOKE=0; CRL=0; ICA=0; ICAN=0; TLSMUT=0; OPENSSL=${OPENSSL:-openssl}; ROLES="M0 M1 M2 L0 L1 L2 P0 P1 J0"
while [ $# -gt 0 ]; do
	case "$1" in
		--batches) BATCHES=$2; shift 2;;
		--keep) KEEP=1; shift;;
		--tls) TLS=1; shift;;
		--cnsa) CNSA=1; shift;;
		--mut) MUT=$2; shift 2;;
		--rotate) ROTATE=1; TLS=1; shift;;
		--revoke) REVOKE=1; TLS=1; shift;;
		--crl) CRL=1; shift;;
		--ica) ICA=1; CRL=1; shift;;
		--ica-node) ICAN=1; REVOKE=1; TLS=1; CRL=1; shift;;
		*) echo "test-raftv-net: неизвестный ключ $1" >&2; exit 2;;
	esac
done

if [ -z "${RV_IN_NS:-}" ]; then
	exec unshare -rn env RV_IN_NS=1 "$0" --batches "$BATCHES" $([ "$KEEP" = 1 ] && echo --keep) \
		$([ "$TLS" = 1 ] && echo --tls) $([ "$CNSA" = 1 ] && echo --cnsa) $([ -n "$MUT" ] && echo --mut "$MUT") \
		$([ "$ROTATE" = 1 ] && echo --rotate) $([ "$REVOKE" = 1 ] && echo --revoke) $([ "$CRL" = 1 ] && echo --crl) $([ "$ICA" = 1 ] && echo --ica) $([ "$ICAN" = 1 ] && echo --ica-node)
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
		noswap) TLSMUT=4;;		# ActorVTls.mutNoSwap = 2
		norevoke) TLSMUT=8;;		# ActorVTls.mutNoRevoke = 3
		noliverevoke) TLSMUT=16;;	# ActorVTls.mutNoLiveRevoke = 4
		nocarevoke) TLSMUT=512;;	# ActorVTls.mutNoCaRevoke = 9: отзыв центра не проверяется (с --ica-node ожидается FAIL)
		"") ;;
		*) echo "test-raftv-net: --mut certswap|stolenkey|noswap|norevoke|noliverevoke|nocarevoke" >&2; exit 2;;
	esac
	if [ "$TLSMUT" != 0 ] && [ "$ROTATE$REVOKE" = 00 ]; then
		echo "test-raftv-net: --mut noswap|norevoke|noliverevoke|nocarevoke — только с --rotate или --revoke" >&2; exit 2
	fi
	[ "$TLSMUT" != 0 ] && EXTRA="$EXTRA --VTLSMUT=$TLSMUT"
	[ "$CRL" = 1 ] && [ "$ROTATE$REVOKE" = 00 ] && { echo "test-raftv-net: --crl и --ica — только с --rotate или --revoke" >&2; exit 2; }
	[ "$ICA" = 1 ] && [ "$ROTATE" = 1 ] && { echo "test-raftv-net: --ica — только с --revoke (смена сертификата идёт без цепочки)" >&2; exit 2; }
	if [ "$ICA" = 1 ]; then
		# сертификаты от промежуточного центра: в файле лист и центр; CRL выдаёт центр
		for r in $ROLES J1; do cp "$work/certs/i-$r.pem" "$work/certs/$r.pem"; cp "$work/certs/i-$r.key" "$work/certs/$r.key"; done
	fi
	if [ "$ICAN" = 1 ]; then
		# один узел (P1) от промежуточного центра, прочие от корня: отзыв самого центра исключает только P1
		cp "$work/certs/i-P1.pem" "$work/certs/P1.pem"; cp "$work/certs/i-P1.key" "$work/certs/P1.key"
	fi
	# Списки отозванных: процессы читают CERTDIR/revoked.txt и crl.pem только по сигналу, до него файлов нет.
	if [ "$ROTATE" = 1 ]; then
		: > "$work/certs/revoke-old.txt"
		for r in $ROLES; do
			"$OPENSSL" x509 -in "$work/certs/$r.pem" -noout -serial | cut -d= -f2 >> "$work/certs/revoke-old.txt" \
				|| { echo "FAIL raftv-net: не прочитать номер $r.pem"; exit 1; }
		done
	fi
	if [ "$REVOKE" = 1 ]; then
		"$OPENSSL" x509 -in "$work/certs/P1.pem" -noout -serial | cut -d= -f2 > "$work/certs/revoke-P1.txt" \
			|| { echo "FAIL raftv-net: не прочитать номер P1.pem"; exit 1; }
	fi
elif [ -n "$MUT" ]; then echo "test-raftv-net: --mut — только с --tls" >&2; exit 2
fi
[ "$ROTATE$REVOKE" != 00 ] && [ "$TLS" != 1 ] && { echo "test-raftv-net: --rotate и --revoke — только с --tls" >&2; exit 2; }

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

# Счётчики каналов процессов (ROLE.tls2: отозванные, смены сертификата) — по файлу dump, пока он есть.
sum_field() {	# номер поля (1 — отозванные, 2 — смены)
	local f v t; t=0
	for f in "$work"/*.tls2; do [ -s "$f" ] || continue; v=$(cut -d' ' -f"$1" "$f"); t=$((t + ${v:-0})); done
	echo "$t"
}
wait_sum() {	# поле, минимум, предел в сотых долях секунды
	local i; for ((i = 0; i < $3; i++)); do [ "$(sum_field "$1")" -ge "$2" ] && return 0; sleep 0.01; done; return 1
}

if [ "$ROTATE" = 1 ]; then
	# Новые сертификаты и ключи на место старых, старые номера — в список отозванных, сигнал: процессы перечитывают
	# свои файлы. Живые соединения со старыми сертификатами рвутся, новые идут с новыми.
	# с CRL корня (crl-all.pem) в нём и старый сертификат J1, которого нет в списке номеров: J1 тоже получает новый
	for r in $ROLES $([ "$CRL" = 1 ] && echo J1); do cp "$work/certs/$r-next.pem" "$work/certs/$r.pem"; cp "$work/certs/$r-next.key" "$work/certs/$r.key"; done
	if [ "$CRL" = 1 ]; then mv "$work/certs/crl-all.pem" "$work/certs/crl.pem"	# CRL корня со всеми старыми сертификатами
	else mv "$work/certs/revoke-old.txt" "$work/certs/revoked.txt"; fi
	echo 1 > "$work/signal"; touch "$work/dump"
	wait_sum 2 6 500 || fail "сертификаты не перечитаны (смен: $(sum_field 2))"
	wait_sum 1 1 500 || fail "живые соединения со старыми сертификатами не порваны (отозванных: $(sum_field 1))"
	echo "raftv-net: сертификаты всех процессов сменены, старые номера отозваны"
fi
if [ "$REVOKE" = 1 ]; then
	if [ "$ICAN" = 1 ]; then mv "$work/certs/crl-root-ica.pem" "$work/certs/crl.pem"
	elif [ "$ICA" = 1 ]; then mv "$work/certs/crl-ica-P1.pem" "$work/certs/crl.pem"
	elif [ "$CRL" = 1 ]; then mv "$work/certs/crl-P1.pem" "$work/certs/crl.pem"
	else mv "$work/certs/revoke-P1.txt" "$work/certs/revoked.txt"; fi
	echo 1 > "$work/signal"; touch "$work/dump"
	wait_sum 1 1 500 || fail "живые соединения с P1 не порваны (отозванных: $(sum_field 1))"
	echo "raftv-net: сертификат P1 отозван, живые соединения с ним порваны"
fi
rm -f "$work/dump"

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

[ "$REVOKE" = 1 ] || stop P1
wait_val "$work/P0.list" "1 1" 6000 || fail "P0: запись P1 не убрана: $(cat "$work/P0.list" 2>/dev/null)"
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
	revoked=0; rotations=0; failed=0
	for r in M0 M1 M2 L0 L1 L2 P0 P1 J0; do
		[ -s "$work/$r.tls" ] || continue
		read rd fl < "$work/$r.tls"; read rv ro < "$work/$r.tls2"
		[ "$rd" -gt 0 ] || fail "$r: нет проверенных каналов TLS"
		revoked=$((revoked + rv)); rotations=$((rotations + ro)); failed=$((failed + fl))
		if [ "$ROTATE$REVOKE" = 00 ]; then [ "$fl" = 0 ] || fail "$r: отвергнуто каналов TLS: $fl"; fi
		if [ "$ROTATE" = 1 ]; then [ "$ro" -ge 1 ] || fail "$r: сертификат не перечитан (смен: $ro)"; fi
	done
	if [ "$ROTATE$REVOKE" != 00 ]; then
		[ "$revoked" -gt 0 ] || fail "отзыв не сработал: отвергнутых отзывом каналов нет"
		echo "raftv-net: смен сертификата $rotations, каналов отвергнуто отзывом $revoked"
	else
		echo "raftv-net: каналы TLS проверены у всех, отвергнутых нет"
	fi
fi
grep -l "TRAP" "$work"/log-* >/dev/null 2>&1 && fail "трап"
touch "$work/stop"
for r in "${!pid[@]}"; do wait_for "$work/$r.done" 500; done
echo "PASS raftv-net"
