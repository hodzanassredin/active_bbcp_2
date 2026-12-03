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
#   tools/test-ants.sh --keep              # не удалять каталог прогона
#
# Сценарий (Obx_devAnts.Cluster): три узла N0..N2 — каждое стадо водит ровно один узел, муравьёв
# сколько задано; вступают N3 и N4 — новому узлу уходит его доля стад, прочие на месте, счётчик
# шагов не убывает, прежние узлы отдали снимки; N1 убит (ProcKill) — его стада поднимаются у
# соседей из его файла снимков; N3 выходит (файл leave-N3) — сохраняет стада и завершается; пауза —
# еда в гнезде равна сумме принесённого, пастухи не видели убывания шагов, трапов в журналах нет,
# принесённое каждым стадом равно пути тех же шагов без переездов (ObxAnts.Replay).
#
# Процессы живут в своём сетевом пространстве (unshare -rn): порты 21000..21007 — только внутри него.
# Перед прогоном — tools/build64.sh --kernel active.
set -u
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

RUNS=1; ANTS=100000; HERDS=""; STEP=150; TICK=20; MUT=0; MUTNAME=""; KEEP=0
while [ $# -gt 0 ]; do
	case "$1" in
		--runs) RUNS="$2"; shift 2;;
		--ants) ANTS="$2"; shift 2;;
		--herds) HERDS="$2"; shift 2;;
		--million) ANTS=1000000; HERDS=1000; shift;;
		--step) STEP="$2"; shift 2;;
		--tick) TICK="$2"; shift 2;;
		--keep) KEEP=1; shift;;
		--mut)
			MUTNAME="$2"
			case "$2" in
				adopt) MUT=256;;	# ObxAntsNode.mutNoAdopt = 8
				food) MUT=2;;	# ObxAnts.mutNoFood = 1
				nestadds) MUT=4;;	# ObxAnts.mutNestAdds = 2
				*) echo "test-ants: --mut adopt|food|nestadds" >&2; exit 2;;
			esac; shift 2;;
		-h|--help) sed -n '2,22p' "$0"; exit 0;;
		*) echo "test-ants: неизвестный ключ $1" >&2; exit 2;;
	esac
done
if [ -z "$HERDS" ]; then HERDS=$ANTS; [ "$HERDS" -gt 100 ] && HERDS=100; fi

[ -x "$INTERP" ] || { echo "test-ants: нет $INTERP — соберите tools/build64.sh --kernel active" >&2; exit 2; }
probe=$(unshare -rn true 2>&1) || { echo "SKIP test-ants: unshare -rn недоступен: $probe"; exit 0; }

work=$(mktemp -d "${TMPDIR:-/tmp}/bbants.XXXXXX") || exit 1
clean() { if [ "$KEEP" = 1 ]; then echo "ants: каталог $work" >&2; else rm -rf "$work"; fi; }
trap clean EXIT INT TERM

pass=0
while [ "$pass" -lt 3 ]; do
	pass=$((pass + 1))
	if "$BB/tools/go64.sh" UnitAssert ObxAnts ObxAntsNode Obx_devAnts >"$work/compile.log" 2>&1; then break; fi
	if [ "$pass" -eq 3 ]; then echo "test-ants: компиляция не удалась:" >&2; tail -40 "$work/compile.log" >&2; exit 1; fi
done

echo "ants: прогонов $RUNS, муравьёв $ANTS, стад $HERDS, шаг $STEP мс${MUTNAME:+, порча $MUTNAME}"
rc=0; run=0
while [ "$run" -lt "$RUNS" ]; do
	run=$((run + 1))
	d="$work/run-$run"; mkdir -p "$d"
	echo 'Obx_devAnts.Cluster' > "$work/cmd"
	out=$(cd "$INSTALL" && unshare -rn sh -c 'ip link set lo up && exec "$@"' sh \
		env LD_LIBRARY_PATH="$INSTALL" timeout -s KILL 900 ./blackbox-console --DIR="$d" --ANTS="$ANTS" --HERDS="$HERDS" \
		--STEP="$STEP" --TICK="$TICK" --MUT="$MUT" < "$work/cmd" 2>&1)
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
