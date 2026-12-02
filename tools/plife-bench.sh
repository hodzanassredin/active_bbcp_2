#!/bin/sh
# Замер Particle Life (ObxLife) на одной нити: шагов в секунду, частиц-шагов,
# проверенных пар и взаимодействий (пар в радиусе сил) в секунду, писем в
# секунду, выделений на шагах (должно быть 0), пик пула узла.
#
#   tools/plife-bench.sh                          # 16 x 16 клеток, 6 видов, 16 частиц на клетку, 400 шагов
#   tools/plife-bench.sh --g 32 --steps 100
#   tools/plife-bench.sh --g 64 --steps 30 --warm 30
#
# Ключи: --g клеток по стороне, --k видов, --per частиц на клетку, --seed
# зерно, --warm шагов разгона, --steps замеряемых шагов. Печатает одну строку
# LIFE ключ=значение ...; память — /usr/bin/time -f %M (КБ), если он есть.
# Перед запуском — tools/build64.sh.
set -eu
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

G=16; K=6; PER=16; SEED=2; WARM=100; STEPS=400
while [ $# -gt 0 ]; do
	case "$1" in
		--g) G=$2; shift 2;;
		--k) K=$2; shift 2;;
		--per) PER=$2; shift 2;;
		--seed) SEED=$2; shift 2;;
		--warm) WARM=$2; shift 2;;
		--steps) STEPS=$2; shift 2;;
		*) echo "plife-bench: неизвестный ключ $1" >&2; exit 2;;
	esac
done
"$BB/tools/go64.sh" ActorV ActorVGrain UnitAssert ObxLife Obx_devLife > "${TMPDIR:-/tmp}/plife-bench-compile.log" 2>&1 \
	|| { tail -20 "${TMPDIR:-/tmp}/plife-bench-compile.log"; exit 1; }
cmd=$(mktemp)
trap 'rm -f "$cmd"' EXIT
echo "Obx_devLife.Bench" > "$cmd"
if [ -x /usr/bin/time ]; then T="/usr/bin/time -f maxrss_kb=%M"; else T=""; fi
(cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" nice $T "$INTERP" --G="$G" --K="$K" --PER="$PER" --SEED="$SEED" \
	--WARM="$WARM" --STEPS="$STEPS" < "$cmd")
