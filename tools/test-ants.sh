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
#   tools/test-ants.sh --tls               # провод узлов — TLS 1.3 (ActorVTls, ADR 0099; сертификаты tools/vtls-certs.sh)
#   tools/test-ants.sh --tls --cnsa        # TLS в режиме CNSA (сертификаты P-384)
#   tools/test-ants.sh --remote            # вторая «машина»: N6 вступает из второго сетевого пространства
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
		--mut)
			MUTNAME="$2"
			case "$2" in
				adopt) MUT=256;;	# ObxAntsNode.mutNoAdopt = 8
				food) MUT=2;;	# ObxAnts.mutNoFood = 1
				nestadds) MUT=4;;	# ObxAnts.mutNestAdds = 2
				certswap|stolenkey) TLS=1;;	# порча сертификатов, не кода
				*) echo "test-ants: --mut adopt|food|nestadds|certswap|stolenkey" >&2; exit 2;;
			esac; shift 2;;
		-h|--help) sed -n '2,32p' "$0"; exit 0;;
		*) echo "test-ants: неизвестный ключ $1" >&2; exit 2;;
	esac
done
if [ -z "$HERDS" ]; then HERDS=$ANTS; [ "$HERDS" -gt 100 ] && HERDS=100; fi
[ "$CNSA" = 1 ] && [ "$TLS" = 0 ] && { echo "test-ants: --cnsa — только с --tls" >&2; exit 2; }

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

EXTRA=""
if [ "$TLS" = 1 ]; then
	c=""; [ "$CNSA" = 1 ] && c=--cnsa
	sh "$BB/tools/vtls-certs.sh" $c "$work/certs" N0 N1 N2 N3 N4 N5 N6 N7 >"$work/certs.log" 2>&1 \
		|| { echo "test-ants: сертификаты не выданы:" >&2; cat "$work/certs.log" >&2; exit 1; }
	EXTRA="--TLS=1 --CERTDIR=$work/certs"; [ "$CNSA" = 1 ] && EXTRA="$EXTRA --CNSA=1"
	case "$MUTNAME" in
		certswap) cp "$work/certs/N0.pem" "$work/certs/N2.pem"; cp "$work/certs/N0.key" "$work/certs/N2.key";;
		stolenkey) cp "$work/certs/stolen-N2.key" "$work/certs/N2.key";;
	esac
fi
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

echo "ants: прогонов $RUNS, муравьёв $ANTS, стад $HERDS, шаг $STEP мс${MUTNAME:+, порча $MUTNAME}$([ "$TLS" = 1 ] && echo ", TLS")$([ "$CNSA" = 1 ] && echo " CNSA")$([ "$REMOTE" = 1 ] && echo ", вторая машина")"
rc=0; run=0
while [ "$run" -lt "$RUNS" ]; do
	run=$((run + 1))
	d="$work/run-$run"; mkdir -p "$d"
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
