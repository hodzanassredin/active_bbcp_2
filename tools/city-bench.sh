#!/bin/sh
# Замер «Города и эпидемии» (ObxCity) на одной нити: жителе-часов в секунду, писем в
# секунду, выделений за замеряемые сутки (должно быть 0), выгруженных и поднятых
# жителей, память на жителя.
#
#   tools/city-bench.sh                              # 8 x 8 районов по 480 жителей, 5 суток после 5 разгона
#   tools/city-bench.sh --side 16 --pd 6240 --days 1 --warm 3          # около 1,6 млн жителей
#   tools/city-bench.sh --idle 2                      # житель без писем 2 часа уходит в хранилище
#   tools/city-bench.sh --map                         # режим «карта»: Калуга, 324 989 жителей (Obx/Rsrc/City/kaluga.cmap)
#   tools/city-bench.sh --map --report                # устройство города по карте, бета, расчётный и измеренный R0
#
# Ключи: --side районов по стороне, --pd жителей в районе (кратно 24), --seed зерно,
# --cases заразных в начале (по умолчанию жителей / 400), --idle часов покоя до выгрузки
# (0 — не выгружать), --warm суток разгона, --days замеряемых суток, --file — жители в FileStore
# (файл city-bench.store в каталоге установки; с --idle > 0). Печатает одну строку
# CITY ключ=значение ... (с --map: CITYMAP; ключи --map [файл], --at район вспышки: -2 самый населённый, -1 по всему
# городу; --report — вместо замера печатает CITYMAP-INFO: единицы мест, среднее расстояние, бета, R0 по расчёту и
# по измерению, --seeds больных для измерения: меньше 0 — на 10 000 жителей, по умолчанию -200); память — /usr/bin/time -f %M (КБ) и память на жителя, если он есть.
# Процесс идёт под nice. Перед запуском — tools/build64.sh.
set -eu
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

SIDE=8; PD=480; SEED=2; CASES=""; IDLE=0; WARM=5; DAYS=5; CMD=Obx_devCity.Bench
MAP=""; AT=-2; SEEDS=-200
while [ $# -gt 0 ]; do
	case "$1" in
		--side) SIDE=$2; shift 2;;
		--pd) PD=$2; shift 2;;
		--seed) SEED=$2; shift 2;;
		--cases) CASES=$2; shift 2;;
		--idle) IDLE=$2; shift 2;;
		--warm) WARM=$2; shift 2;;
		--days) DAYS=$2; shift 2;;
		--file) CMD=Obx_devCityFile.Bench; shift;;
		--map) if [ $# -ge 2 ] && [ "${2#-}" = "$2" ]; then MAP=$2; shift 2; else MAP="Obx/Rsrc/City/kaluga.cmap"; shift; fi
			CMD=Obx_devCityMap.Bench;;
		--report) CMD=Obx_devCityMap.Report; shift;;
		--at) AT=$2; shift 2;;
		--seeds) SEEDS=$2; shift 2;;
		*) echo "city-bench: неизвестный ключ $1" >&2; exit 2;;
	esac
done
if [ -z "$CASES" ]; then
	if [ -n "$MAP" ] || [ "$CMD" = Obx_devCityMap.Report ]; then CASES=-25; else CASES=$((SIDE * SIDE * PD / 400)); fi
fi
[ "$CMD" != Obx_devCityMap.Report ] || [ -n "$MAP" ] || MAP="Obx/Rsrc/City/kaluga.cmap"
"$BB/tools/go64.sh" ActorV ActorVGrain ActorVRemind ActorVWindow ActorVJournal UnitAssert ObxCityMap ObxCity Obx_devCity Obx_devCityFile Obx_devCityMap > "${TMPDIR:-/tmp}/city-bench-compile.log" 2>&1 \
	|| { tail -20 "${TMPDIR:-/tmp}/city-bench-compile.log"; exit 1; }
cmd=$(mktemp)
trap 'rm -f "$cmd"' EXIT
echo "$CMD" > "$cmd"
if [ -x /usr/bin/time ]; then T="/usr/bin/time -f maxrss_kb=%M"; else T=""; fi
(cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" nice $T "$INTERP" --SIDE="$SIDE" --PD="$PD" --SEED="$SEED" --CASES="$CASES" \
	--IDLE="$IDLE" --WARM="$WARM" --DAYS="$DAYS" --MAP="$MAP" --AT="$AT" --SEEDS="$SEEDS" < "$cmd")
