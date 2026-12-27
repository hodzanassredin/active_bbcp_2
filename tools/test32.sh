#!/bin/sh
# Прогон i386-мира: Unit, ядро и задачи (System_devMain, TasksObj, TasksSim,
# StackDirs, SchedTrap), транзакции и хранилища Cas и Kv, Crypto, Async
# (каналы, события, ввод-вывод, рабочие нити, компутоны), Actor, Raft, Web
# (HTTP, WebSocket, WebChain/WebReply, WebElm, WebForm; только ядро active) и примеры
# ObxEvent/ObxWebApp/ObxWebElm/ObxWebForm/ObxWebMulti на 32-битной цели.
#
# Не гоняются на i386 (причина):
#   Check_devMain — проверки самого amd64 (ELF64, PE64, CheckMath64, формат
#     REAL x64);
#   AsyncMpi — нужна C-библиотека MPI (libmpi и mpirun; 32-битной сборки
#     библиотеки на стенде нет, tools/test-mpi.sh — только amd64).
# Замеры Cas_devBench, Kv_devBench, Async_devBench идут как
# тесты (проверяется итог, не время); Spawn на i386 — 10 тыс. задач, а не
# 100 тыс.: 100 тыс. стеков по 64 КБ не помещаются в адресное пространство.
# Async_devStacks — не тест Unit, а замер: этап «stacks» гоняет
# Async_devStacks.Depth и LoadSmall и ждёт строк DEPTH и BENCH без трапа
# (нужен libtest32.so: c_minflt).
# RobustParallel — tools/test-robust.sh --world 32; TLS с openssl —
# tools/test-crypto-tls.sh --world 32.
#
#   tools/test32.sh              # build32.sh, затем все модули
#   tools/test32.sh System_devTasks  # только указанные модули (мир не собирается)
#   tools/test32.sh --list
#   tools/test32.sh --kernel active  # на build/BB32LIN-active (ADR 0070); по умолчанию std
#
# Каждый модуль — отдельный процесс blackbox-console (i386). Итог берётся
# из отчёта UnitRunner («failed 0») и кода завершения. В конце
# проверяется, что прогон не добавил в /tmp имён odc + 9 цифр (файлы
# других процессов стенда не считаются).
#
# libtest32.so собирается флагами tools/i386-toolchain.sh (без sudo).
# Нет 32-битного C-тулчейна — System_devCoTests пропускается с причиной;
# остальные модули от C-помощника не зависят.
set -u
. "$(dirname "$0")/env.sh"

INSTALL="${BB32INSTALL:-$BB32DIR}"
INTERP32="$INSTALL/blackbox-console"

# <модуль>|<marks>|<таймаут>
MANIFEST='Unit_devMain||180
Lin_devFiles|proc slow|600
System_devTasks|proc slow|900
Dev_devOpenArr||180
Dev_devPtrInit|proc|180
Dev_devPushInt||180
Dev_devCCallVar||180
Dev_devCFloat||180
System_devCoTests|proc|300
System_devUnloadGuard|proc|300
System_devTomb|proc|300
System_devHooks|proc|300
System_devPins|proc|300
System_devLater|proc|300'

# Модули, общие с tools/test.sh: пометки, таймаут и зависимости для
# компиляции берутся из tools/tests.txt (столбцы 2–4), чтобы списки двух
# миров не расходились. Порядок — как здесь.
SHARED='System_devInt64 System_devMain System_devOs System_devGcMany System_devWorkerThread System_devThreadHeap System_devTryTrap Comm_devFixes Comm_devFixesLin Lin_devForeignNew Obx_devSun Obx_devVisitor Dev_devProfLin'

# Строка tools/tests.txt для модуля: <модуль>|<marks>|<таймаут>|<зависимости>.
tests_line() {
	grep "^$1|" "$BB/tools/tests.txt" | head -1
}
# Модуль только для ядра active (ADR 0070): колонка «ядро» tools/tests.txt и
# служебные модули задач; на std-установке они не собираются и не гоняются.
std_ok() {
	[ "$BB_KERNEL" = active ] && return 0
	case "$1" in
		System_devTasks|System_devCoTests|System_devUnloadGuard*|System_devUnloadCode|System_devClock|System_devSupport|System_devCRaw|System_devCo|System_devBasic|System_devGcStack|System_devTrapStack) return 1;;
		Async*|Kv_*|Actor*|Raft*|Demo*|ObxEvent*|ObxLife|ObxFile|ObxCity|ObxCityMap|ObxTraffic|ObxTrafficMap|ObxTrafficBld|ObxTrafficDem|ObxTrafficLc|ObxTrafficBus|ObxTrafficPed|ObxTrafficCity|ObxWebApp|ObxWebElm|ObxWebForm|ObxWebMulti) return 1;;
	esac
	case "$(tests_line "$1")" in *"|active") return 1;; esac
	return 0
}
for m in $SHARED; do
	std_ok "$m" || continue
	l=$(tests_line "$m")
	[ -n "$l" ] || { echo "test32: $m нет в tools/tests.txt" >&2; exit 2; }
	MANIFEST="$MANIFEST
$(printf '%s\n' "$l" | cut -d'|' -f1-3)"
done
# Тестовые модули общих тестов и их зависимости по tools/tests.txt (без
# повторов). Модули мира (Crypto*, Actor*, ...) build32.sh уже собрал;
# повторная компиляция того же источника безвредна.
SHARED_DEV=""
for m in $SHARED; do
	std_ok "$m" || continue
	for d in $(tests_line "$m" | cut -d'|' -f4) "$m"; do
		case " $SHARED_DEV " in *" $d "*) ;; *) SHARED_DEV="$SHARED_DEV $d";; esac
	done
done

# Переносимые модули из Mod64 — примеры Obx и тесты рабочих нитей и
# компутонов (компилируются с фильтром Mod64, см. compile_dev32); строки
# манифеста — из tools/tests.txt.
OBXFILE=""; [ "$BB_KERNEL" = active ] && OBXFILE=ObxFile
DEV_MOD64="$OBXFILE ObxCityMap ObxTrafficMap ObxTrafficBld ObxTrafficDem ObxTrafficLc ObxTrafficBus System_devTasksObj System_devTasksSim System_devStackDirs System_devSchedTrap"
for m in System_devTasksObj System_devTasksSim System_devStackDirs System_devSchedTrap; do
	std_ok "$m" || continue
	MANIFEST="$MANIFEST
$(tests_line "$m" | cut -d'|' -f1-3)"
done

LIST=0; only=""
for a in "$@"; do
	case "$a" in
		--list) LIST=1;;
		*) only="$only $a";;
	esac
done
if [ "$LIST" -eq 1 ]; then
	printf '%s\n' "$MANIFEST"; exit 0
fi

if [ -z "$only" ]; then
	if ! "$BB/tools/build32.sh"; then
		echo "test32: сборка i386 не удалась" >&2; exit 1
	fi
fi
[ -x "$INTERP32" ] || { echo "test32: нет $INTERP32 — tools/build32.sh" >&2; exit 2; }

# Поставочный build32.sh подсистемы *_dev не собирает: тестовые модули
# i386 компилируются здесь по требованию (Unit и мир уже собраны).
compile_dev32() {
	log="${TMPDIR:-/tmp}/compile32-$$.log"
	{
		echo 'DevCompiler.InitLogMarks'
		echo "DevLibrarian.EnableDevLib('$INSTALL', '$MOD_FILTER')"
		for m in Unit_devProbe Unit_devBadSetup Unit_devCyr Unit_devMain System_devClock \
			System_devSupport System_devCRaw System_devCo \
			System_devBasic System_devGcStack System_devTrapStack \
			System_devCoTests System_devTasks \
			Lin_devFiles Dev_devOpenArr Dev_devPtrInit Dev_devPushInt Dev_devCCallVar Dev_devCFloat \
			System_devUnloadGuardCode System_devUnloadGuard \
			System_devTombHold System_devTombCode System_devTomb \
			System_devHooks System_devPinHold System_devPinCode System_devPinFree System_devPins \
			System_devLaterHold System_devLaterCode System_devLaterBad System_devLater \
			$(alt_plain $SHARED_DEV); do
			std_ok "$m" || continue
			echo "DevCompiler.CompileThis $m"
		done
		echo 'DevLibrarian.DisableDevLib'
		# Переносимые модули из Mod64: примеры Obx (build64.sh собирает их
		# отдельным циклом после Actor/Async; в Obx/Mod они сломали бы
		# CompileSubs Obx, который идёт раньше Actor) и тесты рабочих нитей и
		# компутонов. Фильтр 'Mod64' меняет только выбор исходника, компилятор
		# и установка остаются i386, поэтому здесь — только явно перечисленные
		# модули без машинных частей.
		echo "DevLibrarian.EnableDevLib('$INSTALL', '$MOD64P_FILTER')"
		for m in $DEV_MOD64; do
			std_ok "$m" || continue
			echo "DevCompiler.CompileThis $m"
		done
		echo 'DevLibrarian.DisableDevLib'
	} > "$log.cmd"
	if ! (cd "$BB" && "$DEV0" < "$log.cmd" > "$log" 2>&1); then
		echo "test32: компиляция тестов не удалась:" >&2
		tail -20 "$log" >&2; rm -f "$log" "$log.cmd"; return 1
	fi
	if grep -qE 'error:|not found|~TRAP|[0-9]+ error[s]? detected' "$log"; then
		echo "test32: ошибки компиляции тестов:" >&2
		grep -nE 'error:|not found|~TRAP|[0-9]+ error' "$log" | head -10 >&2
		rm -f "$log" "$log.cmd"; return 1
	fi
	rm -f "$log" "$log.cmd"
	# Вторые версии модулей (токены B=A, ADR 0115) — после основной компиляции.
	_alt=""; for m in $SHARED_DEV; do case "$m" in *=*) std_ok "$m" && _alt="$_alt $m";; esac; done
	compile_alt DevCompiler "$INSTALL" "$MOD_FILTER" $_alt
}
compile_dev32 || exit 1

# libtest32.so — C-помощник сопрограмм (ucontext, tools/test64.c).
# Пустой stdout tools/i386-toolchain.sh — тулчейна нет: System_devCoTests
# пропускается, остальные модули от C-помощника не зависят.
have_lib=0
if I386FLAGS=$("$BB/tools/i386-toolchain.sh"); then
	if [ -n "$I386FLAGS" ]; then
		# shellcheck disable=SC2086
		if gcc $I386FLAGS -shared -fPIC -O2 -o "$INSTALL/libtest32.so" "$BB/tools/test64.c"; then
			have_lib=1
		else
			echo "test32: сборка libtest32.so не удалась" >&2
		fi
	fi
fi
if [ "$have_lib" -eq 0 ] && [ -f "$INSTALL/libtest32.so" ]; then have_lib=1; fi

run_one() {
	mod="$1"; marks="$2"; tmo="$3"
	out="${TMPDIR:-/tmp}/unit32-$$.out"
	printf 'UnitRunner.Run %s %s quit\n' "$mod" "$marks" \
		| (cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
			timeout -k 5 "$tmo" ./blackbox-console) >"$out" 2>&1
	rc=$?
	grep -E '^(PASS|FAIL|EMPTY|SKIP|== Unit)' "$out" || true
	if [ $rc -ne 0 ]; then
		echo "test32: $mod — процесс завершился с кодом $rc" >&2; tail -15 "$out" >&2
		rm -f "$out"; return 1
	fi
	if grep -q '^== Unit: ' "$out" && grep -q 'failed 0,' "$out" && grep -q '^PASS ' "$out"; then
		rm -f "$out"; return 0
	fi
	echo "test32: $mod — есть провалы или нет итоговой строки" >&2
	tail -15 "$out" >&2; rm -f "$out"; return 1
}

# В /tmp могут жить временные файлы других процессов стенда (например,
# давних исполнителей RobustParallel). Проверяем только прирост.
tmp_count() {
	find /tmp -maxdepth 1 -type f -name 'odc[0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]' 2>/dev/null | wc -l
}
tmp_before=$(tmp_count)

ok=0; bad=0; skipped=0; total=0
while IFS='|' read -r mod marks tmo; do
	[ -n "$mod" ] || continue
	std_ok "$mod" || continue
	if [ -n "$only" ]; then
		case " $only " in *" $mod "*) ;; *) continue;; esac
	fi
	if [ "$have_lib" -eq 0 ] && [ "$mod" = System_devCoTests ]; then
		echo "SKIP System_devCoTests: нет libtest32.so (32-битный C-тулчейн недоступен)"
		skipped=$((skipped + 1)); continue
	fi
	total=$((total + 1))
	echo "test32: $mod (marks='${marks:-}', ${tmo}s)"
	if run_one "$mod" "$marks" "$tmo"; then
		ok=$((ok + 1)); echo "PASS32 $mod"
	else
		bad=$((bad + 1)); echo "FAIL32 $mod"
	fi
done <<EOF
$MANIFEST
EOF

# Проверка уборки: прогон не должен добавить имён odc + 9 цифр.
left=$(find /tmp -maxdepth 1 -type f -name 'odc[0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]' 2>/dev/null | wc -l)
if [ "$left" -gt "$tmp_before" ]; then
	echo "test32: прогон оставил $((left - tmp_before)) временных файлов (было $tmp_before, стало $left)" >&2
	bad=$((bad + 1))
fi

echo "test32: этапов $total, ok $ok, skip $skipped, bad $bad"
[ "$bad" -eq 0 ]
