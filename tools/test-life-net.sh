#!/bin/bash
# Particle Life на кластере (Obx_devLifeNet): клетки ObxLife — виртуальные акторы ActorVGrain на узлах
# ActorVNet по TCP; поле режется на полосы столбцов клеток, ключ клетки привязан к узлу полосы (соль через
# VN.OwnerOf), ореол между полосами идёт письмами Exch по сети (ADR 0064, docs/measurements.md §39).
# Узлы — процессы blackbox-console в своём сетевом пространстве (как tools/test-vants-net.sh).
#
#   tools/test-life-net.sh                         # 3 узла, 6 x 6 клеток, 4 вида, 24 частицы, зерно 7, 200 шагов
#   tools/test-life-net.sh --nodes 2
#   tools/test-life-net.sh --nodes 3 --g 24 --per 16 --k 6 --warm 50 --steps 200 --no-ref     # замер
#   tools/test-life-net.sh --nodes 1 --g 24 --per 16 --k 6 --warm 50 --steps 200 --no-ref     # то же на одном узле
#   tools/test-life-net.sh --lmut 0                # порча: перешедшая частица не отправляется (ожидается FAIL)
#   tools/test-life-net.sh --lmut 1                # порча: ореол не отправляется (ожидается FAIL)
#   tools/test-life-net.sh --nmut 8 --timeout 10   # порча: последнее письмо каждого кадра теряется (ожидается FAIL)
#   tools/test-life-net.sh --keep
#
# Проверяется (на каждом прогоне кластера): частиц ровно G*G*PER, вида каждого — как в начале; клеток на узлах
# ровно G*G, каждая — на своём узле (поднята только на нём); все на шаге WARM+STEPS, вне своей клетки никого;
# шагов клеток G*G*STEPS; отказов Tell нет; писем по сети ушло = принято, потерь и чужих раскладок нет; выделений
# на проходах после разогрева нет. Итог (хеши позиций, скоростей, видов, номеров — сумма по узлам) равен
# прогону на одном узле (того же модуля, без сети и без порч) и между повторами (детерминизм); для мира по умолчанию
# равен золотому хешу Obx_devLife.TestGoldenHash. Печатает частиц-шагов в секунду кластера.
# Перед прогоном — tools/build64.sh.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

NODES=3; G=6; K=4; PER=24; SEED=7; WARM=100; STEPS=100; LMUT=-1; NMUT=-1; KEEP=0; BASE=7600
REF=1; REPEAT=2; TMO=60
while [ $# -gt 0 ]; do
	case "$1" in
		--nodes) NODES=$2; shift 2;;
		--g) G=$2; shift 2;;
		--k) K=$2; shift 2;;
		--per) PER=$2; shift 2;;
		--seed) SEED=$2; shift 2;;
		--warm) WARM=$2; shift 2;;
		--steps) STEPS=$2; shift 2;;
		--lmut) LMUT=$2; shift 2;;
		--nmut) NMUT=$2; shift 2;;
		--timeout) TMO=$2; shift 2;;
		--repeat) REPEAT=$2; shift 2;;
		--no-ref) REF=0; REPEAT=1; shift;;
		--keep) KEEP=1; shift;;
		*) echo "test-life-net: неизвестный ключ $1" >&2; exit 2;;
	esac
done

if [ -z "${VA_IN_NS:-}" ]; then
	exec unshare -rn env VA_IN_NS=1 "$0" --nodes "$NODES" --g "$G" --k "$K" --per "$PER" --seed "$SEED" --warm "$WARM" \
		--steps "$STEPS" --lmut "$LMUT" --nmut "$NMUT" --timeout "$TMO" --repeat "$REPEAT" \
		$([ "$REF" = 0 ] && echo --no-ref) $([ "$KEEP" = 1 ] && echo --keep)
fi
ip link set lo up 2>/dev/null || true

MODS="ActorV ActorVGrain ActorVRemind ActorHash ActorGrain ActorVNet ActorVNetTcp ObxLife Obx_devLifeNet"
"$BB/tools/go64.sh" $MODS > /tmp/lifenet-compile.log 2>&1 || { tail -20 /tmp/lifenet-compile.log; exit 1; }

top=$(mktemp -d "${TMPDIR:-/tmp}/lifenet.XXXXXX")
pids=()
work=""
cleanup() { for p in "${pids[@]}"; do kill -9 "$p" 2>/dev/null; done; [ "$KEEP" = 1 ] && echo "каталог: $top" || rm -rf "$top"; }
trap cleanup EXIT

wait_for() {	# файл, предел в сотых долях секунды
	local i; for ((i = 0; i < $2; i++)); do [ -f "$1" ] && return 0; sleep 0.01; done; return 1
}
fail() { echo "FAIL life-net: $*"; for f in "$work"/log-*; do [ -f "$f" ] && { echo "== $f"; tail -8 "$f"; }; done; exit 1; }

RUNNO=0
# run_cluster <узлов> <порча ObxLife> <порча ActorVNet>: один прогон; итог — в R_*; нарушения — в R_fails
run_cluster() {
	local nodes=$1 lmut=$2 nmut=$3 i port c total=$((G * G * PER)) lim=$((WARM + STEPS)) tm=$((TMO * 100))
	RUNNO=$((RUNNO + 1)); work="$top/run$RUNNO"; mkdir -p "$work"; pids=()
	port=$((BASE + RUNNO * 10))
	echo "Obx_devLifeNet.Run" > "$work/cmd"
	for ((i = 0; i < nodes; i++)); do
		( cd "$INSTALL" && exec env LD_LIBRARY_PATH="$INSTALL" ./blackbox-console --DIR="$work" --ROLE="N$i" --IDX="$i" \
			--N="$nodes" --BASE="$port" --G="$G" --K="$K" --PER="$PER" --SEED="$SEED" --WARM="$WARM" --STEPS="$STEPS" \
			--LMUT="$lmut" --NMUT="$nmut" < "$work/cmd" > "$work/log-N$i.txt" 2>&1 ) &
		pids+=($!)
	done
	for ((i = 0; i < nodes; i++)); do wait_for "$work/N$i.ready" 3000 || fail "N$i не поднялся"; done
	touch "$work/go"
	for ((i = 0; i < nodes; i++)); do wait_for "$work/N$i.p1" "$tm" || fail "N$i не дошёл до шага $WARM за $TMO с (счёт стоит)"; done
	touch "$work/go2"
	for ((i = 0; i < nodes; i++)); do wait_for "$work/N$i.p2" "$tm" || fail "N$i не дошёл до шага $lim за $TMO с (счёт стоит)"; done
	touch "$work/audit"
	for ((i = 0; i < nodes; i++)); do wait_for "$work/N$i.audit" 3000 || fail "N$i: нет итога"; done

	R_total=0; R_h1=0; R_h2=0; R_out=0; R_act=0; R_ms=0; R_allocs=0; R_steps=0; R_ref=0; R_vs=0; R_vr=0; R_fr=0; R_by=0
	R_drop=0; R_bad=0; R_sent=0; R_own=0; R_fails=""; R_stepbad=0
	for ((i = 0; i < nodes; i++)); do
		local t h1 h2 o lo hi act ms al cs rf vs vr fo bo dr bl ls ow
		read t h1 h2 o lo hi act < "$work/N$i.audit"
		read ms al cs rf vs vr fo bo dr bl ls ow < "$work/N$i.p2"
		R_total=$((R_total + t)); R_h1=$((R_h1 + h1)); R_h2=$((R_h2 + h2)); R_out=$((R_out + o)); R_act=$((R_act + act))
		[ "$ms" -gt "$R_ms" ] && R_ms=$ms
		R_allocs=$((R_allocs + al)); R_steps=$((R_steps + cs)); R_ref=$((R_ref + rf)); R_vs=$((R_vs + vs)); R_vr=$((R_vr + vr))
		R_fr=$((R_fr + fo)); R_by=$((R_by + bo)); R_drop=$((R_drop + dr)); R_bad=$((R_bad + bl)); R_sent=$((R_sent + ls)); R_own=$((R_own + ow))
		if [ "$act" -gt 0 ]; then [ "$lo" = "$lim" ] && [ "$hi" = "$lim" ] || R_stepbad=$((R_stepbad + 1)); fi
		[ "$act" = "$ow" ] || R_fails="$R_fails; N$i: поднято клеток $act, на узле должно быть $ow"
	done
	[ "$R_ms" -gt 0 ] || R_ms=1
	[ "$R_total" = "$total" ] || R_fails="$R_fails; частиц $R_total из $total"
	[ "$R_act" = "$((G * G))" ] && [ "$R_own" = "$((G * G))" ] || R_fails="$R_fails; клеток на узлах $R_act (по полосам $R_own) из $((G * G))"
	[ "$R_out" = 0 ] || R_fails="$R_fails; частиц вне своей клетки: $R_out"
	[ "$R_stepbad" = 0 ] || R_fails="$R_fails; узлов не на шаге $lim: $R_stepbad"
	[ "$R_steps" = "$((G * G * STEPS))" ] || R_fails="$R_fails; шагов клеток $R_steps из $((G * G * STEPS))"
	[ "$R_ref" = 0 ] || R_fails="$R_fails; отказов Tell $R_ref"
	[ "$R_vs" = "$R_vr" ] || R_fails="$R_fails; писем по сети ушло $R_vs, принято $R_vr"
	[ "$R_drop" = 0 ] && [ "$R_bad" = 0 ] || R_fails="$R_fails; сеть: потеряно $R_drop, чужих раскладок $R_bad"
	[ "$R_allocs" = 0 ] || R_fails="$R_fails; выделений на проходах после разогрева: $R_allocs"
	[ "$nodes" = 1 ] || [ "$R_vs" -gt 0 ] || R_fails="$R_fails; через границы полос писем не было"
	grep -l "TRAP" "$work"/log-* >/dev/null 2>&1 && R_fails="$R_fails; трап"
	touch "$work/stop"
	for ((i = 0; i < nodes; i++)); do wait_for "$work/N$i.done" 1000; done
	for p in "${pids[@]}"; do kill -9 "$p" 2>/dev/null; wait "$p" 2>/dev/null; done; pids=()
	R_pps=$((R_total * STEPS * 1000 / R_ms))
}

say() {
	echo "life-net: узлов $1: частиц $R_total, клеток $R_act, шагов $STEPS за $R_ms мс: $R_pps частиц-шагов/с ($((STEPS * 1000 / R_ms)) шагов мира/с); писем по сети $R_vs ($((R_vs * 1000 / R_ms))/с), кадров $R_fr, байт $R_by; выделений $R_allocs"
	echo "life-net: хеши: $R_h1 $R_h2"
}

echo "life-net: поле $G x $G клеток, $K видов, $PER частиц на клетку, зерно $SEED, $WARM + $STEPS шагов (lmut=$LMUT nmut=$NMUT)"
fails=""
refh1=""; refh2=""
if [ "$REF" = 1 ]; then
	run_cluster 1 -1 -1; say 1
	[ -z "$R_fails" ] || fail "опорный прогон на одном узле: ${R_fails#; }"
	refh1=$R_h1; refh2=$R_h2
fi
gold=""
[ "$G" = 6 ] && [ "$K" = 4 ] && [ "$PER" = 24 ] && [ "$SEED" = 7 ] && [ "$((WARM + STEPS))" = 200 ] && gold=-67499073914
firsth1=""; firsth2=""
for ((r = 1; r <= REPEAT; r++)); do
	run_cluster "$NODES" "$LMUT" "$NMUT"; say "$NODES"
	[ -z "$R_fails" ] || fails="$fails$R_fails"
	[ -z "$refh1" ] || { [ "$R_h1" = "$refh1" ] && [ "$R_h2" = "$refh2" ] || fails="$fails; итог на $NODES узлах $R_h1 $R_h2 не равен итогу одного узла $refh1 $refh2"; }
	[ -z "$gold" ] || [ "$R_h1" = "$gold" ] || fails="$fails; хеш $R_h1 не равен золотому $gold"
	if [ -z "$firsth1" ]; then firsth1=$R_h1; firsth2=$R_h2
	else [ "$R_h1" = "$firsth1" ] && [ "$R_h2" = "$firsth2" ] || fails="$fails; повтор дал другой итог ($R_h1 вместо $firsth1): нет детерминизма"
	fi
	[ -z "$fails" ] || break
done
[ -z "$fails" ] || fail "${fails#; }"
[ "$REF" = 0 ] || echo "life-net: итог на $NODES узлах равен итогу одного узла и повтору${gold:+, равен золотому хешу}"
echo "PASS life-net"
