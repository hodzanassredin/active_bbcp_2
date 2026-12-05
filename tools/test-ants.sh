#!/bin/bash
# Муравьи в кластере на новом ядре (ObxAnts на ActorVGrain/ActorVNet, ADR 0095): узлы ObxAntsNode —
# процессы blackbox-console, которые запускает и гасит сам тест Obx_devAnts.Cluster через Os
# (ProcLaunch, ProcAlive, ProcKill), без bash-управления процессами.
#
#   tools/test-ants.sh                     # один прогон: 100 000 муравьёв в 100 стадах
#   tools/test-ants.sh --runs 3            # три прогона подряд
#   tools/test-ants.sh --ants 60 --herds 60   # муравей на актор
#   tools/test-ants.sh --million           # 1 000 000 муравьёв в 1000 стадах
#   tools/test-ants.sh --step 150 --tick 20   # период шага стад и ожидание сети узла, мс
#   tools/test-ants.sh --mut adopt         # порча: снимки погибшего не поднимаются (ожидается FAIL)
#   tools/test-ants.sh --mut food          # порча: стадо не пишет гнезду (FAIL)
#   tools/test-ants.sh --mut nestadds      # порча: гнездо прибавляет повторы (FAIL)
#   tools/test-ants.sh --mut certswap      # порча: у N2 сертификат и ключ N0 — подмена сертификата (FAIL; включает --tls)
#   tools/test-ants.sh --mut stolenkey     # порча: у N2 чужой ключ к своему сертификату (FAIL; включает --tls)
#   tools/test-ants.sh --keep              # не удалять каталог прогона
#   tools/test-ants.sh --tls               # провод узлов — TLS 1.3 (ActorVTls, ADR 0100; сертификаты tools/vtls-certs.sh)
#   tools/test-ants.sh --tls --cnsa        # TLS в режиме CNSA (сертификаты P-384)
#   tools/test-ants.sh --remote            # вторая «машина»: N6 вступает из второго сетевого пространства
#   tools/test-ants.sh --rotate            # смена сертификата и ключа N0 без перезапуска, затем отзыв старого (включает --tls; ADR 0103)
#   tools/test-ants.sh --revoke            # отзыв сертификата N2: остальные узлы рвут с ним связь (включает --tls)
#   tools/test-ants.sh --revoke --crl        # отзыв N2 не списком номеров, а CRL корня: файл CERTDIR/crl.pem, сигнал (ADR 0111)
#   tools/test-ants.sh --rotate --crl        # старый сертификат N0 отзывается CRL корня
#   tools/test-ants.sh --revoke --ica        # узлы с сертификатами от промежуточного центра (в файле лист и центр), CRL выдаёт центр
#   tools/test-ants.sh --revoke --ica --cnsa # то же с цепочкой P-384 (CNSA); CRL подписан ECDSA P-384
#   tools/test-ants.sh --rotate --mut noswap       # порча: новый сертификат не подхвачен (FAIL)
#   tools/test-ants.sh --revoke --mut norevoke     # порча: отзыв не проверяется (FAIL)
#   tools/test-ants.sh --revoke --mut noliverevoke # порча: живое соединение отозванного не рвётся (FAIL)
#
# Сценарий (Obx_devAnts.Cluster): три узла N0..N2 — каждое стадо водит ровно один узел, муравьёв
# сколько задано; вступают N3 и N4 — новому узлу уходит его доля стад, прочие на месте, счётчик
# шагов не убывает, прежние узлы отдали снимки; N1 убит (ProcKill) — его стада поднимаются у
# соседей из его файла снимков; N3 выходит (файл leave-N3) — сохраняет стада и завершается; пауза —
# еда в гнезде равна сумме принесённого, пастухи не видели убывания шагов, трапов в журналах нет,
# принесённое каждым стадом равно пути тех же шагов без переездов (ObxAnts.Replay).
#
# Процессы живут в своём сетевом пространстве (unshare -rn): порты 21000..21007 — только внутри него.
# --remote: внутри него ещё одно сетевое пространство («вторая машина», 10.77.0.2), связанное с первым
# (10.77.0.1) парой veth; узлы N0..N5 слушают 10.77.0.1 (--HOST), N6 — 10.77.0.2 (--REMOTE), его запускает
# обёртка nsenter (--REMOTEEXEC); каталог прогона общий, как сетевой каталог двух машин.
# Перед прогоном — tools/build64.sh --kernel active.
set -u
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

RUNS=1; ANTS=100000; HERDS=""; STEP=150; TICK=20; MUT=0; MUTNAME=""; KEEP=0; TLS=0; CNSA=0; REMOTE=0
ROTATE=0; REVOKE=0; CRL=0; ICA=0; TLSMUT=0; OPENSSL=${OPENSSL:-openssl}
while [ $# -gt 0 ]; do
	case "$1" in
		--runs) RUNS="$2"; shift 2;;
		--ants) ANTS="$2"; shift 2;;
		--herds) HERDS="$2"; shift 2;;
		--million) ANTS=1000000; HERDS=1000; shift;;
		--step) STEP="$2"; shift 2;;
		--tick) TICK="$2"; shift 2;;
		--keep) KEEP=1; shift;;
		--tls) TLS=1; shift;;
		--cnsa) CNSA=1; shift;;
		--remote) REMOTE=1; shift;;
		--rotate) ROTATE=1; TLS=1; shift;;
		--revoke) REVOKE=1; TLS=1; shift;;
		--crl) CRL=1; shift;;
		--ica) ICA=1; CRL=1; shift;;
		--mut)
			MUTNAME="$2"
			case "$2" in
				adopt) MUT=256;;	# ObxAntsNode.mutNoAdopt = 8
				food) MUT=2;;	# ObxAnts.mutNoFood = 1
				nestadds) MUT=4;;	# ObxAnts.mutNestAdds = 2
				certswap|stolenkey) TLS=1;;	# порча сертификатов, не кода
				noswap) TLSMUT=4;;		# ActorVTls.mutNoSwap = 2
				norevoke) TLSMUT=8;;		# ActorVTls.mutNoRevoke = 3
				noliverevoke) TLSMUT=16;;	# ActorVTls.mutNoLiveRevoke = 4
				*) echo "test-ants: --mut adopt|food|nestadds|certswap|stolenkey|noswap|norevoke|noliverevoke" >&2; exit 2;;
			esac; shift 2;;
		-h|--help) sed -n '2,36p' "$0"; exit 0;;
		*) echo "test-ants: неизвестный ключ $1" >&2; exit 2;;
	esac
done
if [ -z "$HERDS" ]; then HERDS=$ANTS; [ "$HERDS" -gt 100 ] && HERDS=100; fi
[ "$CNSA" = 1 ] && [ "$TLS" = 0 ] && { echo "test-ants: --cnsa — только с --tls" >&2; exit 2; }
[ "$CRL" = 1 ] && [ "$ROTATE$REVOKE" = 00 ] && { echo "test-ants: --crl и --ica — только с --rotate или --revoke" >&2; exit 2; }
[ "$ICA" = 1 ] && [ "$ROTATE" = 1 ] && { echo "test-ants: --ica — только с --revoke (смена сертификата идёт без цепочки)" >&2; exit 2; }
if [ "$TLSMUT" != 0 ] && [ "$ROTATE$REVOKE" = 00 ]; then
	echo "test-ants: --mut noswap|norevoke|noliverevoke — только с --rotate или --revoke" >&2; exit 2
fi

[ -x "$INTERP" ] || { echo "test-ants: нет $INTERP — соберите tools/build64.sh --kernel active" >&2; exit 2; }
probe=$(unshare -rn true 2>&1) || { echo "SKIP test-ants: unshare -rn недоступен: $probe"; exit 0; }

work=$(mktemp -d "${TMPDIR:-/tmp}/bbants.XXXXXX") || exit 1
clean() { if [ "$KEEP" = 1 ]; then echo "ants: каталог $work" >&2; else rm -rf "$work"; fi; }
trap clean EXIT INT TERM

pass=0
while [ "$pass" -lt 3 ]; do
	pass=$((pass + 1))
	if "$BB/tools/go64.sh" UnitAssert ActorVSec ActorVNetTcp ActorVTls ObxAnts ObxAntsNode Obx_devAnts >"$work/compile.log" 2>&1; then break; fi
	if [ "$pass" -eq 3 ]; then echo "test-ants: компиляция не удалась:" >&2; tail -40 "$work/compile.log" >&2; exit 1; fi
done

# Сертификаты каждого прогона — свои: --rotate заменяет N0.pem и N0.key вторыми.
certs() {
	local c=""
	[ "$CNSA" = 1 ] && c=--cnsa
	rm -rf "$work/certs"
	sh "$BB/tools/vtls-certs.sh" $c "$work/certs" N0 N1 N2 N3 N4 N5 N6 N7 >"$work/certs.log" 2>&1 		|| { echo "test-ants: сертификаты не выданы:" >&2; cat "$work/certs.log" >&2; exit 1; }
	EXTRA="--TLS=1 --CERTDIR=$work/certs"; [ "$CNSA" = 1 ] && EXTRA="$EXTRA --CNSA=1"
	case "$MUTNAME" in
		certswap) cp "$work/certs/N0.pem" "$work/certs/N2.pem"; cp "$work/certs/N0.key" "$work/certs/N2.key";;
		stolenkey) cp "$work/certs/stolen-N2.key" "$work/certs/N2.key";;
	esac
	if [ "$CRL" = 1 ]; then EXTRA="$EXTRA --CRL=1"; fi
	if [ "$ICA" = 1 ]; then
		# узлы от промежуточного центра: сертификат — лист и центр; CRL выдаёт центр
		for i in 0 1 2 3 4 5 6 7; do cp "$work/certs/i-N$i.pem" "$work/certs/N$i.pem"; cp "$work/certs/i-N$i.key" "$work/certs/N$i.key"; done
		EXTRA="$EXTRA --ICA=1"
	fi
	# Списки отозванных: их узлы читают только по сигналу, до него файла revoked.txt (crl.pem) нет.
	if [ "$ROTATE" = 1 ]; then
		"$OPENSSL" x509 -in "$work/certs/N0.pem" -noout -serial | cut -d= -f2 > "$work/certs/revoke-old-N0.txt" 			|| { echo "test-ants: не прочитать номер N0.pem" >&2; exit 1; }
		EXTRA="$EXTRA --ROTATE=1"
	fi
	if [ "$REVOKE" = 1 ]; then
		"$OPENSSL" x509 -in "$work/certs/N2.pem" -noout -serial | cut -d= -f2 > "$work/certs/revoke-N2.txt" 			|| { echo "test-ants: не прочитать номер N2.pem" >&2; exit 1; }
		EXTRA="$EXTRA --REVOKE=1"
	fi
	[ "$TLSMUT" != 0 ] && EXTRA="$EXTRA --TLSMUT=$TLSMUT"
	return 0
}

# Внутренняя часть — в сетевом пространстве: lo, при --remote — второе пространство и veth, затем сценарий.
cat > "$work/inner.sh" <<'INNER'
#!/bin/sh
# inner.sh <каталог прогона> <--remote: 0|1> <аргументы blackbox-console>...
work=$1; remote=$2; shift 2
ip link set lo up || exit 1
if [ "$remote" = 1 ]; then
	rm -f "$work/ns2.pid"
	unshare -n sh -c 'echo $$ > "$1"; exec sleep 100000' sh "$work/ns2.pid" &
	keeper=$!
	i=0; while [ ! -s "$work/ns2.pid" ] && [ $i -lt 200 ]; do sleep 0.01; i=$((i + 1)); done
	ns=$(cat "$work/ns2.pid")
	ip link add va type veth peer name vb && ip link set vb netns "$ns" \
		&& ip addr add 10.77.0.1/24 dev va && ip link set va up \
		&& nsenter -t "$ns" -n sh -c 'ip link set lo up && ip addr add 10.77.0.2/24 dev vb && ip link set vb up' \
		|| { echo "ObxAntsCluster: FAIL второе сетевое пространство не поднято"; kill "$keeper"; exit 1; }
	printf '#!/bin/sh\nexec nsenter -t %s -n -- %s "$@"\n' "$ns" "$PWD/blackbox-console" > "$work/remote.sh"
	chmod +x "$work/remote.sh"
	"$@" --HOST=10.77.0.1 --REMOTE=10.77.0.2 --REMOTEEXEC="$work/remote.sh"
	r=$?; kill "$keeper" 2>/dev/null; exit $r
fi
exec "$@"
INNER

echo "ants: прогонов $RUNS, муравьёв $ANTS, стад $HERDS, шаг $STEP мс${MUTNAME:+, порча $MUTNAME}$([ "$TLS" = 1 ] && echo ", TLS")$([ "$CNSA" = 1 ] && echo " CNSA")$([ "$REMOTE" = 1 ] && echo ", вторая машина")$([ "$ROTATE" = 1 ] && echo ", смена сертификата N0")$([ "$REVOKE" = 1 ] && echo ", отзыв N2")$([ "$ICA" = 1 ] && echo ", CRL центра" || { [ "$CRL" = 1 ] && echo ", CRL корня"; })"
rc=0; run=0
while [ "$run" -lt "$RUNS" ]; do
	run=$((run + 1))
	d="$work/run-$run"; mkdir -p "$d"
	[ "$TLS" = 1 ] && certs
	echo 'Obx_devAnts.Cluster' > "$work/cmd"
	out=$(cd "$INSTALL" && unshare -rn sh "$work/inner.sh" "$work" "$REMOTE" \
		env LD_LIBRARY_PATH="$INSTALL" timeout -s KILL 900 ./blackbox-console --DIR="$d" --ANTS="$ANTS" --HERDS="$HERDS" \
		--STEP="$STEP" --TICK="$TICK" --MUT="$MUT" $EXTRA < "$work/cmd" 2>&1)
	printf '%s\n' "$out" | grep -a '^ObxAntsCluster:' | sed "s/^/ants: прогон $run: /"
	if ! printf '%s\n' "$out" | grep -aq '^ObxAntsCluster: ok'; then
		rc=1
		printf '%s\n' "$out" | grep -av '^ObxAntsCluster:' | tail -20 >&2
		for f in "$d"/log-N*.txt; do [ -f "$f" ] && { echo "--- $f" >&2; tail -8 "$f" >&2; }; done
		break
	fi
done
if [ -n "$MUTNAME" ]; then
	if [ "$rc" = 1 ]; then echo "ants: порча $MUTNAME поймана"; exit 0; fi
	echo "FAIL ants: порча $MUTNAME не поймана" >&2; exit 1
fi
[ "$rc" = 0 ] && echo "ants: все $RUNS прогонов прошли"
exit $rc
